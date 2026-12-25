#include "hs-control/api/common.h"
#include "hs-control/api/definitions.h"
#include "hs-control/deploy_run.h"
#include "hs-control/host_roll.h"
#include "hs-control/world_link.h"
#include "common/hs_audit.h"
#include "common/hs_live_ops.h"
#include "fmt/format.h"
#include <algorithm>
#include <cmath>

namespace hs::control::api {
namespace {
using http::Request;
using http::Response;
using http::Reply;
hs::live::PlayerCommandLimits g_live_player_command_limits;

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

Response LockAnswer(const WorldLink::Result& r, std::optional<bool> expected = {})
{
	if (r.answered && r.status == protocol::Status::Refused)
		return Response::Error(409, "conflict", "World lock changed or maintenance is active. Refresh before proceeding.");
	if (r.answered && r.status == protocol::Status::UnknownOp)
		return Response::Error(503, "unsupported", "Upgrade world to manage the login lock.");
	if (!r.answered || r.status != protocol::Status::Ok || !r.body.contains("locked") ||
	    !r.body.at("locked").is_boolean() || (expected && r.body.at("locked") != *expected))
		return Response::Error(503, "unavailable", "World lock unconfirmed. Refresh before proceeding.");
	return Ok({{"locked", r.body.at("locked")}});
}

bool Maintenance(const Services& s)
{
	return (s.roll && (s.roll->Running() || s.roll->Recovering())) ||
		(s.deploy && (s.deploy->Starting() || s.deploy->Current()));
}

void SetWorldLock(Services& s, Request& req, Reply reply)
{
	auto body = BodyObject(req, reply);
	if (!body) return;
	auto reason = StringField(*body, "reason").value_or("");
	if (!req.query.empty() || body->size() != 3 ||
	    !body->contains("before") || !body->at("before").is_boolean() ||
	    !body->contains("locked") || !body->at("locked").is_boolean() ||
	    body->at("before") == body->at("locked") || reason.size() > 200 ||
	    reason.find_first_not_of(' ') == std::string::npos ||
	    std::any_of(reason.begin(), reason.end(), [](unsigned char c) { return c < 32 || c == 127; }))
		return reply(Response::Error(400, "invalid", "Supply opposite lock states and a nonblank reason of up to 200 bytes."));
	if (s.manual_operations || Maintenance(s))
		return reply(Response::Error(409, "busy", "Another maintenance operation is active."));
	if (!s.world || !s.world->Connected()) return reply(Unavailable());
	if (!BeginManual(s, reply)) return;
	const auto since = s.world->GetState().since;
	const bool before = body->at("before").get<bool>(), locked = body->at("locked").get<bool>();
	auto e = Entry(req, "world", 0, "lock.request");
	e.target_key = "world";
	e.before = Dump({{"locked", before}});
	e.after = Dump({{"locked", locked}});
	e.message = reason;
	// Persist intent first. A lost world reply cannot distinguish success from failure,
	// so never retry the command and never claim the desired state in that outcome.
	s.workers.Then<bool>(s.loop, [e](WorkerContext& ctx) {
		return ctx.connected && ctx.store && ctx.store->WriteAudit(e);
	}, [&s, e, since, before, locked, reply](bool recorded) {
		if (!recorded) return reply(Response::Error(503, "audit_failed", "Request audit failed. No change sent."));
		auto finish = [&s, e, reply](Response result) mutable {
			e.action = "world.lock";
			e.result = result.status == 200 ? "ok" : result.status == 409 ? "denied" : "failed";
			if (result.status != 200) {
				e.after.reset();
				e.message = result.body;
			}
			s.workers.Then<bool>(s.loop, [e](WorkerContext& ctx) {
				return ctx.connected && ctx.store && ctx.store->WriteAudit(e);
			}, [reply, result](bool saved) {
				if (!saved) return reply(Response::Error(503, "audit_failed", "Outcome audit failed. Refresh the lock before proceeding."));
				reply(result);
			});
		};
		if (!s.world || !s.world->Connected() || s.world->GetState().since != since)
			return finish(Response::Error(503, "unavailable", "World connection changed. No change sent."));
		if (Maintenance(s) || s.manual_operations > 1)
			return finish(Response::Error(409, "busy", "Another maintenance operation is active."));
		s.world->Request("world.lock.set", {{"before", before}, {"locked", locked}},
			[finish, locked](WorldLink::Result r) mutable { finish(LockAnswer(r, locked)); }, 5000);
	});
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
		ban ? "" : "AND (a.ban_reason='hs-control moderation' OR a.ban_reason LIKE 'hs-control moderation:%')");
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
		"(a.ban_reason='hs-control moderation' OR a.ban_reason LIKE 'hs-control moderation:%') FROM account a WHERE LOCATE('{}',a.name)>0 ORDER BY a.id LIMIT 51 OFFSET {}",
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
	router.AddSession("GET", "world-lock", auth::kStatusRead, [&s](Request& req, Reply reply) {
		if (!req.query.empty()) return reply(Response::Error(400, "invalid", "No query parameters expected."));
		if (!s.world || !s.world->Connected()) return reply(Unavailable());
		s.world->Request("world.lock.read", json::object(),
			[reply](WorldLink::Result r) { reply(LockAnswer(r)); }, 5000);
	});
	router.AddSession("POST", "world-lock", auth::kStatusRead | auth::kClusterManage,
		[&s](Request& req, Reply reply) { SetWorldLock(s, req, std::move(reply)); });
	router.AddSession("GET", "players", auth::kPlayersRead, [&s](Request& req, Reply reply) {
		Page page;
		if (!page.Read(req)) return reply(Invalid());
		if (!s.world || !s.world->Connected()) return reply(Unavailable());
		s.world->Request("players.list", {{"q", page.query}, {"offset", page.offset},
			{"manage", bool(req.caller->perms & auth::kPlayersManage)},
			{"inspect", bool(req.caller->perms & auth::kPlayersInspect)}, {"operator_key", req.caller->Key()}},
			[reply](WorldLink::Result r) { reply(WorldAnswer(r)); }, 5000);
	});
	router.AddSession("POST", "players/inspect", auth::kPlayersInspect, [&s](Request& req, Reply reply) {
		const auto body = BodyObject(req, reply);
		if (!body) return;
		uint32_t id = 0;
		const auto key = StringField(*body, "selection").value_or("");
		const auto id_it = body->find("id");
		bool valid_id = id_it != body->end() && id_it->is_number_integer();
		if (valid_id) {
			uint64_t value = 0;
			if (id_it->is_number_unsigned()) value = id_it->get<uint64_t>();
			else { const auto signed_value = id_it->get<int64_t>(); valid_id = signed_value > 0; if (valid_id) value = static_cast<uint64_t>(signed_value); }
			valid_id = valid_id && value > 0 && value <= UINT32_MAX;
			if (valid_id) id = static_cast<uint32_t>(value);
		}
		if (!valid_id || body->size() != 2 || key.size() != 32 ||
			key.find_first_not_of("0123456789abcdef") != std::string::npos) return reply(Invalid());
		auto e = Entry(req, "player", id, "inspect.request");
		e.result = "requested";
		s.workers.Then<bool>(s.loop, [e](WorkerContext& ctx) {
			return ctx.connected && ctx.store && ctx.store->WriteAudit(e);
		}, [&s, reply, e, id, key, operator_key = req.caller->Key(), editable = bool(req.caller->perms & auth::kLiveActionsManage)](bool recorded) mutable {
			if (!recorded) return reply(Response::Error(503, "audit_failed", "Inspection audit failed. No player data disclosed."));
			auto finish = [&s, e, reply](Response result) mutable {
				e.action = "player.inspect";
				e.result = result.status == 200 ? "ok" : result.status == 409 ? "denied" : "failed";
				e.message = result.status == 200 ? "live inventory disclosed" : "inspection failed";
				s.workers.Then<bool>(s.loop, [e](WorkerContext& ctx) {
					return ctx.connected && ctx.store && ctx.store->WriteAudit(e);
				}, [reply, result](bool saved) {
					reply(saved ? result : Response::Error(503, "audit_failed", "Inspection outcome audit failed. Do not retry until player state is checked."));
				});
			};
			if (!s.world || !s.world->Connected()) return finish(Unavailable());
			s.world->Request("players.inspect", {{"id", id}, {"selection", key}, {"operator_key", operator_key}},
				[finish, editable](WorldLink::Result r) mutable {
					if (!r.answered) return finish(WorldAnswer(r));
					if (r.status != protocol::Status::Ok) {
						const auto reason = r.body.is_object() ? r.body.value("reason", std::string()) : std::string();
						if (reason == "stale") return finish(Response::Error(409, "stale_selection", "The selected player is no longer available."));
						if (reason == "busy") return finish(Response::Error(429, "busy", "The selected player is busy. Try again shortly."));
						if (reason == "too_large") return finish(Response::Error(413, "inspection_too_large", "The player inspection exceeds the safe response limit."));
						return finish(WorldAnswer(r));
					}
					auto out = r.body;
					out["editable"] = editable;
					finish(Ok(out));
				}, 5500);
		});
	});
	auto dispatch_player_action = [&s](Request& req, Reply reply, uint32_t id, std::string key,
									std::string action, std::string msg, json position = json::object(), json inventory_action = json::object()) {
		if (key.size() != 32 || key.find_first_not_of("0123456789abcdef") != std::string::npos ||
			(action == "message" && msg.empty()) || msg.size() > 200 ||
			std::any_of(msg.begin(), msg.end(), [](unsigned char c){ return c < 32 || c == 127; })) return reply(Invalid());
		const uint64_t operator_id = req.caller && req.caller->admin_id > 0
			? static_cast<uint64_t>(req.caller->admin_id) : 0;
		auto command_lease = g_live_player_command_limits.Acquire(operator_id);
		if (!command_lease) return reply(Response::Error(429, "rate_limited", "Live command limit reached. Try again shortly."));
		auto e = Entry(req, "player", id, action);
		if (action == "move_item" || action == "remove_item" || action == "set_item" || action == "update_item") e.before = inventory_action.dump();
		if (action == "set_coin") e.after = inventory_action.dump();
		// Record operator intent before dispatch; never persist selection tokens
		// or private player message text in the audit log.
		auto intent = e;
		intent.action = "player." + action + ".request";
		intent.result = "requested";
		if (action == "ban") intent.message = msg;
		auto finish = [&s, e, reply, command_lease](WorldLink::Result r) mutable {
			if (!r.answered) {
				e.result = "failed";
				e.message = "outcome unknown: World did not answer";
			} else {
				auto message = r.body.is_object() ? r.body.find("message") : r.body.end();
				e.message = message != r.body.end() && message->is_string()
					? message->get<std::string>() : protocol::StatusName(r.status);
				e.result = r.status == protocol::Status::Ok ? "ok" :
					r.status == protocol::Status::Refused ? "denied" : "failed";
			}
			s.workers.Then<bool>(s.loop, [e](WorkerContext& ctx) {
				return ctx.connected && ctx.store && ctx.store->WriteAudit(e);
			}, [r, reply, command_lease](bool ok) {
				reply(ok ? WorldAnswer(r) : Response::Error(503, "audit_failed", "Audit failed. Check player state before retrying."));
			});
		};
		s.workers.Then<bool>(s.loop, [intent](WorkerContext& ctx) {
			return ctx.connected && ctx.store && ctx.store->WriteAudit(intent);
		}, [&s, reply, id, key, action, msg, position, inventory_action, operator_key = req.caller->Key(), finish, command_lease](bool recorded) mutable {
			if (!recorded) return reply(Response::Error(503, "audit_failed", "Request audit failed. No player action sent."));
			if (!s.world || !s.world->Connected()) return finish(WorldLink::Result{});
			json command{{"id", id}, {"selection", key}, {"action", action}, {"message", msg}, {"position", position},
				{"operator_key", operator_key}};
			if (action == "move_item") {
				command["from_slot"] = inventory_action.value("from_slot", 0u);
				command["to_slot"] = inventory_action.value("to_slot", 0u);
				command["expected_from_item_id"] = inventory_action.value("expected_from_item_id", 0u);
				command["expected_to_item_id"] = inventory_action.value("expected_to_item_id", 0u);
			}
			else if (action == "remove_item") command["inventory_remove"] = inventory_action;
			else if (action == "set_item" || action == "update_item") command["inventory_item"] = inventory_action;
			else if (action == "set_coin") command["inventory_coin"] = inventory_action;
			s.world->Request("players.action", command, finish, 5500);
		});
	};
	router.AddSession("POST", "players/inventory/move", auth::kLiveActionsManage, [dispatch_player_action](Request& req, Reply reply) {
		const auto body = BodyObject(req, reply);
		if (!body) return;
		uint32_t id = 0;
		std::string action;
		const auto key = StringField(*body, "selection").value_or("");
		auto read_u32 = [&body](const char* field, uint32_t max, uint32_t& value) {
			auto it = body->find(field);
			if (it == body->end() || !it->is_number_integer()) return false;
			if (it->is_number_unsigned()) { const auto n = it->get<uint64_t>(); if (n > max) return false; value = static_cast<uint32_t>(n); return true; }
			const auto n = it->get<int64_t>();
			if (n < 0 || static_cast<uint64_t>(n) > max) return false;
			value = static_cast<uint32_t>(n);
			return true;
		};
		uint32_t from_slot = 0, to_slot = 0, expected_from = 0, expected_to = 0;
		if (!Input(*body, id, action) || action != "move_item" || body->size() != 7 ||
		    !read_u32("from_slot", INT16_MAX, from_slot) || !read_u32("to_slot", INT16_MAX, to_slot) ||
		    !read_u32("expected_from_item_id", UINT32_MAX, expected_from) || expected_from == 0 ||
		    !read_u32("expected_to_item_id", UINT32_MAX, expected_to) ||
		    !hs::live::ValidPlayerInventoryMoveRequest(from_slot, to_slot, expected_from, expected_to)) return reply(Invalid());
		const json inventory_action{{"from_slot", from_slot}, {"to_slot", to_slot},
			{"expected_from_item_id", expected_from}, {"expected_to_item_id", expected_to}};
		dispatch_player_action(req, reply, id, key, "move_item", "", json::object(), inventory_action);
	});
	router.AddSession("POST", "players/inventory/remove", auth::kLiveActionsManage, [dispatch_player_action](Request& req, Reply reply) {
		const auto body = BodyObject(req, reply);
		if (!body) return;
		uint32_t id = 0;
		std::string action;
		const auto key = StringField(*body, "selection").value_or("");
		auto read_u32 = [&body](const char* field, uint32_t max, uint32_t& value) {
			auto it = body->find(field);
			if (it == body->end() || !it->is_number_integer()) return false;
			if (it->is_number_unsigned()) { const auto n = it->get<uint64_t>(); if (n > max) return false; value = static_cast<uint32_t>(n); return true; }
			const auto n = it->get<int64_t>();
			if (n < 0 || static_cast<uint64_t>(n) > max) return false;
			value = static_cast<uint32_t>(n);
			return true;
		};
		uint32_t slot = 0, expected_item = 0;
		if (!Input(*body, id, action) || action != "remove_item" || body->size() != 6 ||
		    !read_u32("slot", INT16_MAX, slot) || !read_u32("expected_item_id", UINT32_MAX, expected_item) ||
		    !body->contains("force_empty") || !body->at("force_empty").is_boolean() ||
		    !hs::live::ValidPlayerInventoryRemove(slot, expected_item)) return reply(Invalid());
		const json inventory_action{{"slot", slot}, {"expected_item_id", expected_item}, {"force_empty", body->at("force_empty")}};
		dispatch_player_action(req, reply, id, key, "remove_item", "", json::object(), inventory_action);
	});
	router.AddSession("POST", "players/inventory/item", auth::kLiveActionsManage, [dispatch_player_action](Request& req, Reply reply) {
		const auto body = BodyObject(req, reply);
		if (!body) return;
		uint32_t id = 0, slot = 0, expected_item = 0, item_id = 0, color = 0;
		std::string action;
		const auto key = StringField(*body, "selection").value_or("");
		auto read_u32 = [&body](const char* field, uint32_t max, uint32_t& value) {
			auto it = body->find(field);
			if (it == body->end() || !it->is_number_integer()) return false;
			if (it->is_number_unsigned()) { const auto n = it->get<uint64_t>(); if (n > max) return false; value = static_cast<uint32_t>(n); return true; }
			const auto n = it->get<int64_t>();
			if (n < 0 || static_cast<uint64_t>(n) > max) return false;
			value = static_cast<uint32_t>(n);
			return true;
		};
		auto known_field = [](const std::string& field) {
			return field == "id" || field == "selection" || field == "action" || field == "slot" ||
				field == "expected_item_id" || field == "item_id" || field == "charges" ||
				field == "attuned" || field == "color" || field == "augments";
		};
		if (!Input(*body, id, action) || (action != "set_item" && action != "update_item") ||
			std::any_of(body->items().begin(), body->items().end(), [&known_field](const auto& field) { return !known_field(field.key()); }) ||
			(action == "update_item" && body->contains("item_id")) ||
			!read_u32("slot", INT16_MAX, slot) ||
			!read_u32("expected_item_id", UINT32_MAX, expected_item) ||
			(action == "set_item" && !read_u32("item_id", UINT32_MAX, item_id))) return reply(Invalid());
		bool charges_present = false;
		int32_t charges = 0;
		if (body->contains("charges")) {
			const auto& value = body->at("charges");
			if (!value.is_number_integer()) return reply(Invalid());
			const auto n = value.get<int64_t>();
			if (n < INT32_MIN || n > INT32_MAX) return reply(Invalid());
			charges = static_cast<int32_t>(n);
			charges_present = true;
		}
		if (body->contains("attuned") && !body->at("attuned").is_boolean()) return reply(Invalid());
		if (body->contains("color") && !read_u32("color", UINT32_MAX, color)) return reply(Invalid());
		uint32_t augment_count = 0;
		if (body->contains("augments")) {
			const auto& augments = body->at("augments");
			if (!augments.is_array() || augments.size() > hs::live::kPlayerInventoryAugmentSlots) return reply(Invalid());
			augment_count = static_cast<uint32_t>(augments.size());
			for (const auto& augment : augments) {
				if (!augment.is_number_integer() || augment.get<int64_t>() < 0 || augment.get<uint64_t>() > UINT32_MAX) return reply(Invalid());
			}
		}
		const bool valid = action == "set_item"
			? hs::live::ValidPlayerInventorySet(slot, item_id, charges_present, charges, augment_count)
			: hs::live::ValidPlayerInventoryUpdate(slot, expected_item, charges_present, charges, augment_count);
		if (!valid) return reply(Invalid());
		json inventory_action{{"slot", slot}, {"expected_item_id", expected_item}};
		if (action == "set_item") inventory_action["item_id"] = item_id;
		if (charges_present) inventory_action["charges"] = charges;
		for (const auto* field : {"attuned", "color", "augments"}) if (body->contains(field)) inventory_action[field] = body->at(field);
		dispatch_player_action(req, reply, id, key, action, "", json::object(), inventory_action);
	});
	router.AddSession("POST", "players/inventory/coin", auth::kLiveActionsManage, [dispatch_player_action](Request& req, Reply reply) {
		const auto body = BodyObject(req, reply);
		if (!body) return;
		uint32_t id = 0;
		std::string action;
		const auto key = StringField(*body, "selection").value_or("");
		auto read_u32 = [&body](const char* field, uint32_t max, uint32_t& value) {
			auto it = body->find(field);
			if (it == body->end() || !it->is_number_integer()) return false;
			if (it->is_number_unsigned()) { const auto n = it->get<uint64_t>(); if (n > max) return false; value = static_cast<uint32_t>(n); return true; }
			const auto n = it->get<int64_t>();
			if (n < 0 || static_cast<uint64_t>(n) > max) return false;
			value = static_cast<uint32_t>(n);
			return true;
		};
		uint32_t platinum = 0, gold = 0, silver = 0, copper = 0;
		if (!Input(*body, id, action) || action != "set_coin" || body->size() != 7 ||
			!read_u32("platinum", hs::live::kPlayerCoinDenominationMax, platinum) ||
			!read_u32("gold", hs::live::kPlayerCoinDenominationMax, gold) ||
			!read_u32("silver", hs::live::kPlayerCoinDenominationMax, silver) ||
			!read_u32("copper", hs::live::kPlayerCoinDenominationMax, copper) ||
			!hs::live::ValidPlayerCoin(platinum, gold, silver, copper)) return reply(Invalid());
		const json inventory_action{{"platinum", platinum}, {"gold", gold}, {"silver", silver}, {"copper", copper}};
		dispatch_player_action(req, reply, id, key, "set_coin", "", json::object(), inventory_action);
	});
	router.AddSession("POST", "players/action", auth::kPlayersManage, [&s, dispatch_player_action](Request& req, Reply reply) {
		const auto body = BodyObject(req, reply);
		if (!body) return;
		uint32_t id;
		std::string action;
		auto key = StringField(*body, "selection").value_or("");
		auto msg = StringField(*body, "message").value_or("");
		if (!Input(*body, id, action) || (action != "kick" && action != "message")) return reply(Invalid());
		dispatch_player_action(req, reply, id, std::move(key), std::move(action), std::move(msg));
	});
	router.AddSession("POST", "players/heal", auth::kLiveActionsManage, [dispatch_player_action](Request& req, Reply reply) {
		const auto body = BodyObject(req, reply);
		if (!body) return;
		uint32_t id = 0;
		std::string action;
		auto key = StringField(*body, "selection").value_or("");
		if (!Input(*body, id, action) || action != "heal" || !body->contains("selection") || body->size() != 3)
			return reply(Invalid());
		dispatch_player_action(req, reply, id, std::move(key), "heal", "");
	});
	router.AddSession("POST", "players/teleport", auth::kLiveActionsManage, [dispatch_player_action](Request& req, Reply reply) {
		const auto body = BodyObject(req, reply);
		if (!body) return;
		uint32_t id = 0;
		std::string action;
		const auto key = StringField(*body, "selection").value_or("");
		if (!Input(*body, id, action) || action != "teleport" || !body->contains("selection") || !body->contains("position") || body->size() != 4)
			return reply(Invalid());
		const auto& position = body->at("position");
		if (!position.is_object() || position.size() != 3) return reply(Invalid());
		for (const auto* field : {"x", "y", "z"}) {
			const auto value = position.find(field);
			if (value == position.end() || !value->is_number()) return reply(Invalid());
			const double number = value->get<double>();
			if (!live::FinitePositionComponent(number)) return reply(Invalid());
		}
		dispatch_player_action(req, reply, id, key, "teleport", "", position);
	});
	router.AddSession("POST", "players/summon", auth::kLiveActionsManage, [dispatch_player_action](Request& req, Reply reply) {
		const auto body = BodyObject(req, reply);
		if (!body) return;
		uint32_t id = 0;
		std::string action;
		const auto key = StringField(*body, "selection").value_or("");
		if (!Input(*body, id, action) || action != "summon" || !body->contains("selection") || !body->contains("position") || body->size() != 4)
			return reply(Invalid());
		const auto& position = body->at("position");
		if (!position.is_object() || position.size() != 3) return reply(Invalid());
		for (const auto* field : {"x", "y", "z"}) {
			const auto value = position.find(field);
			if (value == position.end() || !value->is_number()) return reply(Invalid());
			const double number = value->get<double>();
			if (!live::FinitePositionComponent(number)) return reply(Invalid());
		}
		dispatch_player_action(req, reply, id, key, "summon", "", position);
	});
	router.AddSession("POST", "players/kill", auth::kLiveActionsManage, [dispatch_player_action](Request& req, Reply reply) {
		const auto body = BodyObject(req, reply);
		if (!body) return;
		uint32_t id = 0;
		std::string action;
		const auto key = StringField(*body, "selection").value_or("");
		if (!Input(*body, id, action) || action != "kill" || !body->contains("selection") || body->size() != 3)
			return reply(Invalid());
		dispatch_player_action(req, reply, id, key, "kill", "");
	});
	router.AddSession("POST", "players/ban", auth::kLiveActionsManage, [dispatch_player_action](Request& req, Reply reply) {
		const auto body = BodyObject(req, reply);
		if (!body) return;
		uint32_t id = 0;
		std::string action;
		const auto key = StringField(*body, "selection").value_or("");
		const auto reason = StringField(*body, "reason").value_or("");
		if (!Input(*body, id, action) || action != "ban" || !body->contains("selection") ||
			!body->contains("reason") || body->size() != 4 || !live::ValidPlayerBanReason(reason)) return reply(Invalid());
		dispatch_player_action(req, reply, id, key, "ban", reason);
	});
	router.AddSession("GET", "rules", auth::kRulesRead, [&s](Request&, Reply reply) {
		if (!s.world || !s.world->Connected()) return reply(Unavailable());
		s.world->Request("rules.list", json::object(), [&s, reply](WorldLink::Result r) {
			if (!r.answered || r.status != protocol::Status::Ok) return reply(WorldAnswer(r));
			s.workers.Then<Response>(s.loop, [body = r.body](WorkerContext& ctx) {
				if (!ctx.connected) return Unavailable();
				auto out = body;
				DescribeRules(out);
				auto stored = ctx.db.QueryDatabase(fmt::format(
					"SELECT rule_name,rule_value FROM rule_values WHERE ruleset_id={}", body.value("id", 0)));
				if (!stored.Success()) return Unavailable();
				json values = json::object();
				for (auto row = stored.begin(); row != stored.end(); ++row)
					if (row[0] && row[1] && out.at("types").contains(row[0])) values[row[0]] = row[1];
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
