/*	EQEmu: EQEmulator

	Copyright (C) 2001-2026 EQEmulator Development Team

	This program is free software; you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation; either version 3 of the License, or
	(at your option) any later version.

	This program is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with this program. If not, see <http://www.gnu.org/licenses/>.
*/
#include "hs-control/api/live_inspect.h"
#include "hs-control/live_hosts.h"

#include "hs-control/api/common.h"
#include "hs-control/host_links.h"
#include "common/hs_host_protocol.h"
#include "common/hs_audit.h"
#include "common/hs_live_ops.h"

#include <algorithm>
#include <charconv>
#include <string_view>

namespace hs::control::api {
namespace {
using http::Reply;
using http::Request;
using http::Response;
using json = nlohmann::json;
hs::live::PlayerCommandLimits g_live_npc_action_limits;

bool ParseU32(const std::string& text, uint32_t& value)
{
	if (text.empty()) return false;
	const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
	return error == std::errc{} && end == text.data() + text.size();
}

bool ValidZone(const std::string& zone)
{
	return !zone.empty() && zone.size() <= 32 &&
		zone.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") == std::string::npos;
}

bool ValidUtf8(std::string_view text)
{
	for (size_t i = 0; i < text.size();) {
		const auto lead = static_cast<unsigned char>(text[i]);
		if (lead < 0x80) { ++i; continue; }
		size_t width = 0;
		if (lead >= 0xc2 && lead <= 0xdf) width = 2;
		else if (lead >= 0xe0 && lead <= 0xef) width = 3;
		else if (lead >= 0xf0 && lead <= 0xf4) width = 4;
		else return false;
		if (i + width > text.size()) return false;
		for (size_t j = 1; j < width; ++j) {
			const auto next = static_cast<unsigned char>(text[i + j]);
			if ((next & 0xc0) != 0x80) return false;
			if (j == 1 && ((lead == 0xe0 && next < 0xa0) || (lead == 0xed && next >= 0xa0) ||
			               (lead == 0xf0 && next < 0x90) || (lead == 0xf4 && next >= 0x90))) return false;
		}
		i += width;
	}
	return true;
}

bool ReadUnsigned(const json& object, const char* key, uint64_t maximum, uint64_t& value)
{
	const auto it = object.find(key);
	if (it == object.end() || !it->is_number_integer()) return false;
	if (it->is_number_unsigned()) value = it->get<uint64_t>();
	else {
		const auto signed_value = it->get<int64_t>();
		if (signed_value < 0) return false;
		value = static_cast<uint64_t>(signed_value);
	}
	return value <= maximum;
}

hs::audit::Entry NpcActionAudit(const Request& req, const std::string& host, const std::string& zone,
	uint32_t instance, uint32_t id, uint32_t kind, uint32_t token, std::string_view action, bool requested)
{
	hs::audit::Entry e;
	e.source = req.caller->AuditSource();
	e.admin_id = req.caller->admin_id;
	e.admin_name = req.caller->name;
	e.role = auth::RoleName(req.caller->role);
	e.request_id = req.request_id;
	e.action = std::string(hs::live::NpcActionAuditName(action, requested, kind));
	e.target_type = kind == 3 ? "npc_corpse" : kind == 2 ? "pet" : "npc";
	e.target_key = json{{"host", host}, {"zone", zone}, {"instance_id", instance}, {"id", id}, {"token", token}}.dump();
	e.result = requested ? "requested" : "failed";
	return e;
}

bool ValidSnapshot(const json& value, uint8_t kind, bool editable_allowed)
{
	const bool has_revision = value.is_object() && value.contains("revision");
	const auto valid_unsigned = [](const json& number, uint64_t max) {
		if (!number.is_number_integer()) return false;
		if (number.is_number_unsigned()) return number.get<uint64_t>() <= max;
		const auto signed_value = number.get<int64_t>();
		return signed_value >= 0 && static_cast<uint64_t>(signed_value) <= max;
	};
	const auto valid_charges = [](const json& number) {
		if (!number.is_number_integer()) return false;
		if (number.is_number_unsigned()) return number.get<uint64_t>() <= 32767;
		const auto value = number.get<int64_t>();
		return value >= -1 && value <= 32767;
	};
	if (!value.is_object() || !value.contains("status") || !value["status"].is_string() || value["status"] != "ok" ||
	    value.size() != (has_revision ? 6u : 5u) || !value.contains("kind") || !valid_unsigned(value["kind"], UINT8_MAX) ||
	    value["kind"].get<uint64_t>() != kind ||
	    !value.contains("editable") || !value["editable"].is_boolean() ||
	    (!has_revision && value["editable"] != false) ||
	    (value["editable"] == true && (!editable_allowed || (kind != 1 && kind != 3))) ||
	    (has_revision && (!value["revision"].is_string() || value["revision"].get_ref<const std::string&>().size() != 64)) ||
	    !value.contains("coin") || !value["coin"].is_object() || value["coin"].size() != 4 ||
	    !value.contains("items") || !value["items"].is_array() || value["items"].size() > 256) return false;
	if (has_revision) {
		for (const unsigned char c : value["revision"].get_ref<const std::string&>()) {
			if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
		}
	}
	uint64_t expected_index = 0;
	for (const char* denomination : {"platinum", "gold", "silver", "copper"}) {
		const auto it = value["coin"].find(denomination);
		if (it == value["coin"].end() || !it->is_number_integer()) return false;
		if (it->is_number_unsigned()) {
			if (it->get<uint64_t>() > UINT32_MAX) return false;
		}
		else if (it->get<int64_t>() < 0 || static_cast<uint64_t>(it->get<int64_t>()) > UINT32_MAX) return false;
	}
	for (const auto& item : value["items"]) {
		if (!item.is_object() || item.size() != 5 || !item.contains("index") || !item["index"].is_number_integer() ||
		    !item.contains("item_id") || !item["item_id"].is_number_integer() ||
		    !item.contains("name") || !item["name"].is_string() || item["name"].get_ref<const std::string&>().size() > 128 ||
		    !item.contains("icon") || !item["icon"].is_number_integer() ||
		    !item.contains("charges") || !item["charges"].is_number_integer()) return false;
		if (!valid_unsigned(item["index"], UINT16_MAX) ||
		    (has_revision && item["index"].get<uint64_t>() != expected_index) ||
		    !valid_unsigned(item["item_id"], UINT32_MAX) ||
		    !valid_unsigned(item["icon"], UINT32_MAX) || !valid_charges(item["charges"])) return false;
		++expected_index;
	}
	return value.dump().size() <= 64 * 1024;
}
} // namespace

void RegisterLiveInspect(http::Router& router, Services& s)
{
	router.AddSession("POST", "live/loot", auth::kLiveActionsManage, [&s](Request& req, Reply reply) {
		const auto body = BodyObject(req, reply);
		if (!body) return;
		const auto host = StringField(*body, "host").value_or("");
		const auto zone = StringField(*body, "zone").value_or("");
		const auto operation = StringField(*body, "op").value_or("");
		const auto name_it = body->find("name");
		uint64_t instance = 0, id = 0, kind = 0, token = 0;
		if (!req.query.empty() || body->size() < 8 || host.empty() || host.size() > 64 || !ValidZone(zone) ||
		    (operation != "add" && operation != "update" && operation != "remove" && operation != "clear" && operation != "coin") ||
		    !ReadUnsigned(*body, "instance_id", UINT32_MAX, instance) || !ReadUnsigned(*body, "id", UINT16_MAX, id) || id == 0 ||
		    !ReadUnsigned(*body, "kind", UINT8_MAX, kind) || (kind != 1 && kind != 3) ||
		    !ReadUnsigned(*body, "token", UINT32_MAX, token) || token == 0 || name_it == body->end() || !name_it->is_string()) {
			return reply(Response::Error(400, "invalid", "Supply one live NPC or NPC corpse selection and a supported loot operation."));
		}
		const auto& name = name_it->get_ref<const std::string&>();
		if (!ValidUtf8(name) || !hs::live::ValidLiveActorName(name))
			return reply(Response::Error(400, "invalid", "name must contain 1 to 189 UTF-8 bytes without control characters"));
		const auto revision = StringField(*body, "revision").value_or("");
		if (revision.size() != 64 || !std::all_of(revision.begin(), revision.end(), [](unsigned char c) {
			return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
		})) return reply(Response::Error(400, "invalid_revision", "A current 64-character loot revision is required."));
		const auto allowed = [operation](std::string_view key) {
			if (key == "host" || key == "zone" || key == "instance_id" || key == "id" || key == "kind" ||
			    key == "token" || key == "name" || key == "revision" || key == "op") return true;
			if (operation == "add") return key == "item_id" || key == "charges" || key == "equip" || key == "augments";
			if (operation == "update") return key == "index" || key == "expected_item_id" || key == "item_id" ||
				key == "charges" || key == "equip" || key == "augments";
			if (operation == "remove") return key == "index" || key == "item_id";
			if (operation == "coin") return key == "platinum" || key == "gold" || key == "silver" || key == "copper";
			return false;
		};
		for (auto it = body->begin(); it != body->end(); ++it)
			if (!allowed(it.key())) return reply(Response::Error(400, "invalid", "Unknown or inapplicable live loot field."));
		uint64_t item_id = 0, index = 0, expected_item_id = 0, charges = 0;
		if (operation == "add" && (!ReadUnsigned(*body, "item_id", UINT32_MAX, item_id) || item_id == 0))
			return reply(Response::Error(400, "invalid", "add requires a positive item_id."));
		if (operation == "update" && (!ReadUnsigned(*body, "index", UINT16_MAX, index) ||
		    !ReadUnsigned(*body, "item_id", UINT32_MAX, item_id) || item_id == 0 ||
		    !ReadUnsigned(*body, "expected_item_id", UINT32_MAX, expected_item_id) || expected_item_id == 0))
			return reply(Response::Error(400, "invalid", "update requires index, expected_item_id and a positive item_id."));
		if (operation == "remove" && (!ReadUnsigned(*body, "index", UINT16_MAX, index) ||
		    !ReadUnsigned(*body, "item_id", UINT32_MAX, item_id) || item_id == 0))
			return reply(Response::Error(400, "invalid", "remove requires index and item_id."));
		if (body->contains("charges") && (operation == "add" || operation == "update") &&
		    !ReadUnsigned(*body, "charges", 32766, charges))
			return reply(Response::Error(400, "invalid", "charges must be from 0 through 32766."));
		if (body->contains("equip") && !body->at("equip").is_boolean())
			return reply(Response::Error(400, "invalid", "equip must be a boolean."));
		if (body->contains("augments")) {
			const auto& augments = body->at("augments");
			if (!augments.is_array() || augments.size() > 6 || !std::all_of(augments.begin(), augments.end(), [](const json& n) {
				return n.is_number_integer() && (n.is_number_unsigned() ? n.get<uint64_t>() <= UINT32_MAX
					: n.get<int64_t>() >= 0 && static_cast<uint64_t>(n.get<int64_t>()) <= UINT32_MAX);
			})) return reply(Response::Error(400, "invalid", "augments must contain at most six item identifiers."));
		}
		if (operation == "coin") {
			for (const char* denomination : {"platinum", "gold", "silver", "copper"}) {
				uint64_t amount = 0;
				if (!ReadUnsigned(*body, denomination, 100000000, amount))
					return reply(Response::Error(400, "invalid", "coin requires four denominations from 0 through 100000000."));
			}
		}
		if (operation == "clear" && body->size() != 9)
			return reply(Response::Error(400, "invalid", "clear accepts only the live actor and revision fields."));
		if (!LiveHostAllowed(s.live_position_hosts, host)) return reply(Response::Error(403, "host_not_allowed", "the zone host is not authorized for live loot edits"));
		if (!s.hosts) return reply(Response::Error(503, "host_listener_unavailable", "the zone-host listener is not configured"));
		json edit = *body;
		for (const char* key : {"host", "zone", "instance_id", "id", "kind", "token", "name"}) edit.erase(key);
		edit["revision"] = revision;
		if (edit.dump().size() > 4096) return reply(Response::Error(413, "too_large", "the live loot edit request is too large"));
		const uint64_t operator_id = req.caller && req.caller->admin_id > 0 ? req.caller->admin_id : 0;
		auto command_lease = g_live_npc_action_limits.Acquire(operator_id);
		if (!command_lease) return reply(Response::Error(429, "rate_limited", "Live command limit reached. Try again shortly."));
		hs::audit::Entry audit;
		audit.source = req.caller->AuditSource();
		audit.admin_id = req.caller->admin_id;
		audit.admin_name = req.caller->name;
		audit.role = auth::RoleName(req.caller->role);
		audit.request_id = req.request_id;
		audit.action = std::string(kind == 1 ? "npc.loot." : "npc_corpse.loot.") + operation + ".request";
		audit.target_type = kind == 1 ? "npc" : "npc_corpse";
		audit.target_key = json{{"host", host}, {"zone", zone}, {"instance_id", instance}, {"id", id},
		                        {"token", token}, {"name", name}}.dump();
		audit.before = edit.dump();
		audit.result = "requested";
		s.workers.Then<bool>(s.loop, [audit](WorkerContext& ctx) {
			return ctx.connected && ctx.store && ctx.store->WriteAudit(audit);
		}, [&s, reply, audit, host, zone, instance, id, kind, token, name, edit = std::move(edit), operation, command_lease](bool recorded) mutable {
			if (!recorded) return reply(Response::Error(503, "audit_failed", "Action audit failed. No live loot edit was sent."));
			auto finish = [&s, reply, audit, command_lease](Response result, std::optional<std::string> after = std::nullopt) mutable {
				auto outcome = audit;
				outcome.action = audit.action.substr(0, audit.action.size() - std::string(".request").size());
				outcome.result = result.error_code == "outcome_unknown" ? "unknown" :
				                 result.status == 200 ? "ok" : result.status == 409 ? "denied" : "failed";
				outcome.after = std::move(after);
				outcome.message = result.error_code.empty() ? (result.status == 200 ? "Live loot edit completed." : "Live loot edit did not complete.") : result.error_code;
				s.workers.Then<bool>(s.loop, [outcome](WorkerContext& ctx) {
					return ctx.connected && ctx.store && ctx.store->WriteAudit(outcome);
				}, [reply, result, command_lease](bool saved) {
					reply(saved ? result : Response::Error(503, "audit_failed", "Outcome audit failed. Inspect the loot before retrying."));
				});
			};
			s.hosts->Request(host, hs::hosts::op::kZoneLiveLootEdit,
				json{{"zone", zone}, {"instance_id", instance}, {"id", id}, {"actor_kind", kind}, {"token", token}, {"name", name}, {"edit", edit}},
				[finish](protocol::PendingRequests::Result result) mutable {
					const auto reason = result.body.find("reason");
					const std::string_view reason_text = reason != result.body.end() && reason->is_string()
						? std::string_view(reason->get_ref<const std::string&>()) : std::string_view{};
				if (hs::live::NpcActionOutcomeUnknown(result.answered, reason_text) || result.status == protocol::Status::Failed)
						return finish(Response::Error(503, "outcome_unknown", "Zone host did not confirm the loot edit. Inspect before retrying."));
					if (result.status != protocol::Status::Ok)
						return finish(Response::Error(result.status == protocol::Status::Refused ? 409 : 502, "zone_edit_failed", "Zone host refused or failed the live loot edit."));
					const auto data = result.body.find("data");
					if (data == result.body.end() || !data->is_object() || !data->contains("status") || !data->at("status").is_string())
						return finish(Response::Error(503, "outcome_unknown", "Zone host returned no reliable result. Inspect before retrying."));
					const auto status = data->at("status").get<std::string>();
					if (status == "ok" && data->contains("revision") && data->at("revision").is_string())
						return finish(Ok(*data), data->at("revision").get<std::string>());
					if (status == "stale") return finish(Response::Error(409, "stale_loot", "Loot changed since inspection. Refresh before editing."));
					if (status == "refused") return finish(Response::Error(409, "loot_edit_refused", "The zone refused the live loot edit."));
					if (status == "disabled") return finish(Response::Error(409, "live_actions_disabled", "Live actions are disabled in this zone."));
					if (status == "unsafe_position") return finish(Response::Error(409, "unsafe_position", "Move destination has no safe collision ground within 20 units."));
					if (status == "too_large") return finish(Response::Error(413, "loot_snapshot_too_large", "The live loot snapshot is at its bounded capacity."));
					if (status == "invalid_item") return finish(Response::Error(400, "invalid_item", "The item or augment selection is invalid."));
					if (status == "invalid_loot") return finish(Response::Error(502, "invalid_loot", "The zone could not validate the current live loot snapshot."));
					if (status == "invalid_selection") return finish(Response::Error(409, "stale_selection", "The selected NPC or NPC corpse is no longer available."));
					if (status == "outcome_unknown") return finish(Response::Error(503, "outcome_unknown", "The edit may have completed. Inspect before retrying."));
					return finish(Response::Error(400, "invalid_loot_edit", "The zone rejected the live loot edit."));
				}, 10000);
		});
	});
	router.AddSession("POST", "live/action", auth::kLiveActionsManage, [&s](Request& req, Reply reply) {
		const auto body = BodyObject(req, reply);
		if (!body) return;
		const auto host = StringField(*body, "host").value_or("");
		const auto zone = StringField(*body, "zone").value_or("");
		const auto action = StringField(*body, "action").value_or("");
		uint64_t instance = 0, id = 0, kind = 0, token = 0;
		if (!req.query.empty() || body->size() != (action == "move" ? 9u : 8u) || host.empty() || host.size() > 64 ||
		    !ValidZone(zone) ||
		    !ReadUnsigned(*body, "instance_id", UINT32_MAX, instance) ||
		    !ReadUnsigned(*body, "id", UINT16_MAX, id) || id == 0 ||
		    !ReadUnsigned(*body, "kind", UINT8_MAX, kind) ||
		    !ReadUnsigned(*body, "token", UINT32_MAX, token) || token == 0 ||
		    !body->contains("name") || !body->at("name").is_string()) {
			return reply(Response::Error(400, "invalid", "Supply one live actor (NPC, pet or NPC corpse) selection and a supported action."));
		}
		json position = nullptr;
		if (action == "move") {
			const auto pos = body->find("position");
			if (pos == body->end() || !pos->is_object() || pos->size() != 3 || !pos->contains("x") || !pos->contains("y") || !pos->contains("z") ||
			    !pos->at("x").is_number() || !pos->at("y").is_number() || !pos->at("z").is_number())
				return reply(Response::Error(400, "invalid", "move requires numeric x, y and z position components."));
			position = *pos;
			for (const char* key : {"x", "y", "z"}) {
				const double component = position.at(key).get<double>();
				if (!hs::live::FinitePositionComponent(component))
					return reply(Response::Error(400, "invalid", "move position must be finite and within supported bounds."));
			}
		}
		for (auto it = body->begin(); it != body->end(); ++it) {
			if (it.key() != "host" && it.key() != "zone" && it.key() != "instance_id" && it.key() != "id" &&
			    it.key() != "kind" && it.key() != "token" && it.key() != "name" && it.key() != "action" && it.key() != "position") {
				return reply(Response::Error(400, "invalid", "Unknown live action field."));
			}
		}
		if (action != "move" && body->contains("position"))
			return reply(Response::Error(400, "invalid", "position is only valid for a move action."));
		const auto& name = body->at("name").get_ref<const std::string&>();
		const std::string actor_noun = kind == 2 ? "pet" : "NPC";
		if (!ValidUtf8(name) || !hs::live::ValidLiveActorName(name))
			return reply(Response::Error(400, "invalid", "name must contain 1 to 189 UTF-8 bytes without control characters"));
		if (!hs::live::ValidLiveNpcAction(static_cast<uint32_t>(id), static_cast<uint32_t>(kind), static_cast<uint32_t>(token), name, action))
			return reply(Response::Error(400, "invalid", "Live actor action selection is invalid."));
		if (!LiveHostAllowed(s.live_position_hosts, host)) return reply(Response::Error(403, "host_not_allowed", "the zone host is not authorized for live actions"));
		if (!s.hosts) return reply(Response::Error(503, "host_listener_unavailable", "the zone-host listener is not configured"));
		const uint64_t operator_id = req.caller && req.caller->admin_id > 0 ? req.caller->admin_id : 0;
		auto command_lease = g_live_npc_action_limits.Acquire(operator_id);
		if (!command_lease) return reply(Response::Error(429, "rate_limited", "Live command limit reached. Try again shortly."));
		auto audit = NpcActionAudit(req, host, zone, static_cast<uint32_t>(instance), static_cast<uint32_t>(id),
		                            static_cast<uint32_t>(kind), static_cast<uint32_t>(token), action, true);
		if (action == "move") audit.before = position.dump();
		s.workers.Then<bool>(s.loop, [audit](WorkerContext& ctx) {
			return ctx.connected && ctx.store && ctx.store->WriteAudit(audit);
		}, [&s, reply, audit, host, zone, instance, id, kind, token, name, action, position, command_lease, actor_noun](bool recorded) mutable {
			if (!recorded) return reply(Response::Error(503, "audit_failed", "Action audit failed. No " + actor_noun + " action was sent."));
			auto finish = [&s, reply, audit, action, command_lease](Response result, std::optional<std::string> after = std::nullopt) mutable {
				auto outcome = audit;
				const uint32_t actor_kind = audit.target_type == "npc_corpse" ? 3 : audit.target_type == "pet" ? 2 : 1;
				outcome.action = std::string(hs::live::NpcActionAuditName(action, false, actor_kind));
				outcome.result = result.error_code == "outcome_unknown" ? "unknown" :
					                 result.status == 200 ? "ok" : result.status == 409 ? "denied" : "failed";
				outcome.message = hs::live::NpcActionAuditMessage(action, result.status, result.error_code, actor_kind);
				if (after) outcome.after = *after;
				s.workers.Then<bool>(s.loop, [outcome](WorkerContext& ctx) {
					return ctx.connected && ctx.store && ctx.store->WriteAudit(outcome);
				}, [reply, result, command_lease](bool saved) {
						reply(saved ? result : Response::Error(503, "audit_failed", "Outcome audit failed. Inspect the actor before retrying."));
				});
			};
			json request{{"zone", zone}, {"instance_id", instance}, {"id", id}, {"actor_kind", kind},
			             {"token", token}, {"name", name}, {"action", action}};
			if (action == "move") request["position"] = position;
			s.hosts->Request(host, hs::hosts::op::kZoneLiveAction, std::move(request),
				[finish, action, kind, actor_noun](protocol::PendingRequests::Result result) mutable {
					const auto reason = result.body.find("reason");
					const std::string_view reason_text = reason != result.body.end() && reason->is_string()
						? std::string_view(reason->get_ref<const std::string&>()) : std::string_view{};
					if (hs::live::NpcActionOutcomeUnknown(result.answered, reason_text) || result.status == protocol::Status::Failed) {
						return finish(Response::Error(503, "outcome_unknown", "Zone host did not complete the action. Inspect the " + actor_noun + " before retrying."));
					}
					if (result.status != protocol::Status::Ok) {
						return finish(Response::Error(result.status == protocol::Status::Refused ? 409 : 502,
							"zone_action_failed", "Zone host refused or failed the " + actor_noun + " action."));
					}
					const auto data = result.body.find("data");
					if (data == result.body.end() || !data->is_object() || !data->contains("status") || !data->at("status").is_string())
						return finish(Response::Error(503, "outcome_unknown", "Zone host returned no reliable action result. Inspect the " + actor_noun + " before retrying."));
					const auto status = data->at("status").get<std::string>();
					if (status == "ok") {
						if (action == "move") {
							const auto landed = data->find("position");
							if (landed == data->end() || !landed->is_array() || landed->size() != 3 ||
							    !(*landed)[0].is_number() || !(*landed)[1].is_number() || !(*landed)[2].is_number() ||
							    !hs::live::FinitePositionComponent((*landed)[0].get<double>()) ||
							    !hs::live::FinitePositionComponent((*landed)[1].get<double>()) ||
							    !hs::live::FinitePositionComponent((*landed)[2].get<double>()))
								return finish(Response::Error(503, "outcome_unknown", "Zone host returned no reliable move result. Inspect the " + actor_noun + " before retrying."));
							const auto landed_json = Ok({{"message", std::string(hs::live::NpcActionAuditMessage(action, 200, "", static_cast<uint32_t>(kind)))}, {"position", *landed}});
							return finish(landed_json, landed->dump());
						}
						return finish(Ok({{"message", std::string(hs::live::NpcActionAuditMessage(action, 200, "", static_cast<uint32_t>(kind)))}}));
					}
					if (status == "stale") return finish(Response::Error(409, "stale_selection", "The selected " + actor_noun + " is no longer present. Refresh the zone map."));
					if (status == "refused") return finish(Response::Error(409, "action_refused", "The zone refused the " + actor_noun + " action; refresh its live state before retrying."));
					if (status == "disabled") return finish(Response::Error(409, "live_actions_disabled", "Live actions are disabled in this zone."));
					if (status == "unsafe_position") return finish(Response::Error(409, "unsafe_position", "Move destination has no safe collision ground within 20 units."));
					return finish(Response::Error(503, "outcome_unknown", "Zone host returned an unknown action result. Inspect the " + actor_noun + " before retrying."));
				}, 10000);
		});
	});
	router.AddSession("GET", "live/inspect", auth::kLiveInspectRead, [&s](Request& req, Reply reply) {
		const auto host = req.QueryParam("host").value_or("");
		const auto zone = req.QueryParam("zone").value_or("");
		uint32_t instance = 0, id = 0, token = 0, kind_value = 0;
		if (!LiveHostAllowed(s.live_position_hosts, host)) {
			reply(Response::Error(403, "host_not_allowed", "the zone host is not authorized for live inspection"));
			return;
		}
		if (host.empty() || host.size() > 64 || !ValidZone(zone) ||
		    !ParseU32(req.QueryParam("instance_id").value_or("0"), instance) ||
		    !ParseU32(req.QueryParam("id").value_or(""), id) ||
		    !ParseU32(req.QueryParam("token").value_or(""), token) ||
		    !ParseU32(req.QueryParam("kind").value_or(""), kind_value) ||
		    id == 0 || token == 0 || kind_value < 1 || kind_value > 3) {
			reply(Response::Error(400, "invalid", "host, zone, instance_id, id, kind, or token is invalid"));
			return;
		}
		const auto name = req.QueryParam("name").value_or("");
		if (!ValidUtf8(name) || !hs::live::ValidLiveActorName(name)) {
			reply(Response::Error(400, "invalid", "name must contain 1 to 189 UTF-8 bytes without control characters"));
			return;
		}
		if (!s.hosts) {
			reply(Response::Error(503, "host_listener_unavailable", "the zone-host listener is not configured"));
			return;
		}
		const auto kind = static_cast<uint8_t>(kind_value);
		const bool editable_allowed = req.caller && (req.caller->perms & auth::kLiveActionsManage);
		s.hosts->Request(host, hs::hosts::op::kZoneLiveInspect,
			json{{"zone", zone}, {"instance_id", instance}, {"actor_kind", kind}, {"id", id},
			     {"token", token}, {"name", name}},
			[reply = std::move(reply), kind, editable_allowed](protocol::PendingRequests::Result result) mutable {
				if (!result.answered) {
					reply(Response::Error(504, "host_timeout", "zone host did not answer live inspection"));
					return;
				}
				if (result.status != protocol::Status::Ok) {
					std::string error_code = "host_failed";
					std::string error_message = "zone host refused or failed live inspection";
					if (result.status == protocol::Status::Refused) {
						const auto reason = result.body.find("reason");
						if (reason != result.body.end() && reason->is_string()) {
							const auto& value = reason->get_ref<const std::string&>();
							if (value == "bad_request" || value == "busy" || value == "unknown_zone" || value == "unsupported") {
								error_code = "host_" + value;
							}
						}
						const auto message = result.body.find("message");
						if (message != result.body.end() && message->is_string()) {
							const auto& value = message->get_ref<const std::string&>();
							if (value.size() <= 256 && std::none_of(value.begin(), value.end(), [](unsigned char c) {
								return c < 0x20 || c == 0x7f;
							})) error_message = value;
						}
					}
					reply(Response::Error(result.status == protocol::Status::Refused ? 409 : 502,
					                     error_code, error_message));
					return;
				}
				const auto data = result.body.find("data");
				if (data == result.body.end() || !data->is_object()) {
					reply(Response::Error(502, "invalid_host_reply", "zone host returned an invalid inspection payload"));
					return;
				}
				const auto status_it = data->find("status");
				if (status_it == data->end() || !status_it->is_string()) {
					reply(Response::Error(502, "invalid_host_reply", "zone host returned an invalid inspection payload"));
					return;
				}
				const auto& status = status_it->get_ref<const std::string&>();
				if (status == "stale") {
					reply(Response::Error(409, "stale_selection", "the selected live actor is no longer present"));
					return;
				}
				if (status == "too_large") {
					reply(Response::Error(413, "inspection_too_large", "the live loot snapshot exceeds its response limit"));
					return;
				}
				if (status == "disabled") {
					reply(Response::Error(409, "live_inspection_disabled", "live NPC inspection is disabled for this zone"));
					return;
				}
				if (status == "invalid_selection") {
					reply(Response::Error(400, "invalid_selection", "the zone rejected the live actor selection"));
					return;
				}
				if (status == "invalid_loot") {
					reply(Response::Error(502, "invalid_loot", "the zone could not resolve a valid item in the live loot snapshot"));
					return;
				}
				if (!ValidSnapshot(*data, kind, editable_allowed)) {
					reply(Response::Error(502, "invalid_host_reply", "zone host returned an invalid inspection payload"));
					return;
				}
				json snapshot = *data;
					snapshot["editable"] = editable_allowed && (kind == 1 || kind == 3) &&
					                       snapshot.contains("revision") && snapshot.value("editable", false);
				reply(Ok(std::move(snapshot)));
			}, 10000);
	});
}
} // namespace hs::control::api
