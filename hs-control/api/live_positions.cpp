/*	EQEmu: EQEmulator

	Copyright (C) 2001-2026 EQEmu Development Team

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
#include "hs-control/api/common.h"
#include "hs-control/live_hosts.h"
#include "hs-control/host_links.h"
#include "hs-control/ws_hub.h"

#include "common/hs_host_protocol.h"

#include <charconv>
#include <cmath>
#include <algorithm>
#include <array>

namespace hs::control::api {
namespace {
using http::Reply;
using http::Request;
using http::Response;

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

bool ReadRayPoint(const json& body, const char* key, std::array<float, 3>& point)
{
	const auto value = body.find(key);
	if (value == body.end() || !value->is_array() || value->size() != point.size()) return false;
	for (size_t i = 0; i < point.size(); ++i) {
		if (!(*value)[i].is_number()) return false;
		const auto coordinate = (*value)[i].get<double>();
		if (!std::isfinite(coordinate) || std::abs(coordinate) > 2000000.0) return false;
		point[i] = static_cast<float>(coordinate);
	}
	return true;
}

bool ReadInstance(const json& body, uint32_t& instance)
{
	const auto value = body.find("instance_id");
	if (value == body.end()) { instance = 0; return true; }
	if (!value->is_number_integer()) return false;
	if (value->is_number_unsigned()) {
		const auto raw = value->get<uint64_t>();
		if (raw > UINT32_MAX) return false;
		instance = static_cast<uint32_t>(raw);
		return true;
	}
	const auto raw = value->get<int64_t>();
	if (raw < 0 || static_cast<uint64_t>(raw) > UINT32_MAX) return false;
	instance = static_cast<uint32_t>(raw);
	return true;
}
} // namespace

void RegisterLivePositions(http::Router& router, Services& s)
{
	router.AddSession("GET", "live/map-geometry", auth::kLivePositionsRead, [&s](Request& req, Reply reply) {
		const auto host = req.QueryParam("host").value_or("");
		const auto zone = req.QueryParam("zone").value_or("");
		uint32_t instance = 0, offset = 0, count = 0;
		if (!LiveHostAllowed(s.live_position_hosts, host)) return reply(Response::Error(403, "host_not_allowed", "the zone host is not authorized for map reads"));
		if (host.empty() || host.size() > 64 || !ValidZone(zone) ||
		    !ParseU32(req.QueryParam("instance_id").value_or("0"), instance) ||
		    !ParseU32(req.QueryParam("offset").value_or(""), offset) ||
		    !ParseU32(req.QueryParam("count").value_or(""), count) || count == 0 || count > 3000)
			return reply(Response::Error(400, "invalid", "host, zone, instance_id, offset or count is invalid"));
		if (!s.hosts) return reply(Response::Error(503, "host_listener_unavailable", "the zone-host listener is not configured"));
		s.hosts->Request(host, hs::hosts::op::kZoneLiveMapGeometry,
			json{{"zone", zone}, {"instance_id", instance}, {"offset", offset}, {"count", count}},
			[reply = std::move(reply), zone, instance, offset, count](protocol::PendingRequests::Result result) mutable {
				if (!result.answered) return reply(Response::Error(504, "host_timeout", result.error.empty() ? "zone host did not answer" : result.error));
				if (result.status != protocol::Status::Ok) {
					const auto reason = result.body.find("reason");
					const auto message = result.body.find("message");
					return reply(Response::Error(result.status == protocol::Status::Refused ? 409 : 502,
						reason != result.body.end() && reason->is_string() ? reason->get<std::string>() : "host_failed",
						message != result.body.end() && message->is_string() ? message->get<std::string>() : "zone host refused map geometry"));
				}
				const auto data = result.body.find("data");
				std::string data_status;
				if (data != result.body.end() && data->is_object()) {
					const auto status = data->find("status");
					if (status != data->end() && status->is_string()) data_status = status->get<std::string>();
				}
				if (data_status == "unavailable")
					return reply(Response::Error(409, "map_unavailable", "the selected zone has no loaded collision map"));
				if (data_status == "disabled")
					return reply(Response::Error(409, "live_positions_disabled", "live positions are disabled in the selected zone"));
				if (data_status == "invalid_range")
					return reply(Response::Error(400, "invalid_range", "the requested collision triangle range is outside the zone map"));
				if (data == result.body.end() || !data->is_object() || data_status != "ok" ||
				    !data->contains("offset") || !data->at("offset").is_number_unsigned() || data->at("offset").get<uint64_t>() != offset ||
				    !data->contains("total") || !data->at("total").is_number_unsigned() || data->at("total").get<uint64_t>() > 2000000 ||
				    !data->contains("vertices") || !data->at("vertices").is_array())
					return reply(Response::Error(502, "invalid_host_reply", "zone host returned invalid collision geometry"));
				const auto total = data->at("total").get<uint32_t>();
				if (offset >= total || data->at("vertices").size() != static_cast<size_t>(std::min<uint32_t>(count, total - offset)) * 9)
					return reply(Response::Error(502, "invalid_host_reply", "zone host returned an incomplete collision triangle chunk"));
				for (const auto& value : data->at("vertices")) {
					if (!value.is_number() || !std::isfinite(value.get<double>()) || std::abs(value.get<double>()) > 100000.0)
						return reply(Response::Error(502, "invalid_host_reply", "zone host returned an invalid collision vertex"));
				}
				return reply(Ok(json{{"zone", zone}, {"instance_id", instance}, {"offset", offset}, {"total", total}, {"vertices", data->at("vertices")}}));
			}, 10000);
	});

	router.AddSession("POST", "live/map-pick", auth::kLivePositionsRead, [&s](Request& req, Reply reply) {
		const auto body = BodyObject(req, reply);
		if (!body) return;
		const auto host = StringField(*body, "host");
		const auto zone = StringField(*body, "zone");
		uint32_t instance = 0;
		std::array<float, 3> from{}, to{};
		for (auto it = body->begin(); it != body->end(); ++it)
			if (it.key() != "host" && it.key() != "zone" && it.key() != "instance_id" && it.key() != "from" && it.key() != "to")
				return reply(Response::Error(400, "invalid", "the map-pick request contains an unknown field"));
		if (!host || !zone || host->empty() || host->size() > 64 || !ValidZone(*zone) ||
		    !ReadInstance(*body, instance) ||
		    !ReadRayPoint(*body, "from", from) || !ReadRayPoint(*body, "to", to))
			return reply(Response::Error(400, "invalid", "host, zone, instance_id, from and to are invalid"));
		if (!LiveHostAllowed(s.live_position_hosts, *host)) return reply(Response::Error(403, "host_not_allowed", "the zone host is not authorized for map reads"));
		const auto dx = static_cast<double>(to[0]) - from[0];
		const auto dy = static_cast<double>(to[1]) - from[1];
		const auto dz = static_cast<double>(to[2]) - from[2];
		if (std::sqrt(dx * dx + dy * dy + dz * dz) < 0.01)
			return reply(Response::Error(400, "invalid", "the map-pick ray must have distinct endpoints"));
		if (!s.hosts) return reply(Response::Error(503, "host_listener_unavailable", "the zone-host listener is not configured"));
		s.hosts->Request(*host, hs::hosts::op::kZoneLiveMapPick,
			json{{"zone", *zone}, {"instance_id", instance}, {"from", from}, {"to", to}},
			[reply = std::move(reply), zone = *zone, instance](protocol::PendingRequests::Result result) mutable {
				if (!result.answered) return reply(Response::Error(504, "host_timeout", result.error.empty() ? "zone host did not answer" : result.error));
				if (result.status != protocol::Status::Ok) {
					const auto reason = result.body.find("reason");
					const auto message = result.body.find("message");
					return reply(Response::Error(result.status == protocol::Status::Refused ? 409 : 502,
						reason != result.body.end() && reason->is_string() ? reason->get<std::string>() : "host_failed",
						message != result.body.end() && message->is_string() ? message->get<std::string>() : "zone host refused map picking"));
				}
				const auto data = result.body.find("data");
				std::string status;
				if (data != result.body.end() && data->is_object()) {
					const auto value = data->find("status");
					if (value != data->end() && value->is_string()) status = value->get<std::string>();
				}
				if (status == "unavailable") return reply(Response::Error(409, "map_unavailable", "the selected zone has no loaded collision map"));
				if (status == "disabled") return reply(Response::Error(409, "live_positions_disabled", "live positions are disabled in the selected zone"));
				if (status == "no_hit") return reply(Response::Error(404, "no_hit", "the camera ray did not intersect the zone collision map"));
				if (status == "invalid_ray") return reply(Response::Error(400, "invalid_ray", "the zone rejected the camera ray"));
				if (data == result.body.end() || !data->is_object() || status != "ok" ||
				    !data->contains("position") || !data->at("position").is_array() || data->at("position").size() != 3)
					return reply(Response::Error(502, "invalid_host_reply", "zone host returned an invalid terrain point"));
				for (const auto& coordinate : data->at("position"))
					if (!coordinate.is_number() || !std::isfinite(coordinate.get<double>()) || std::abs(coordinate.get<double>()) > 100000.0)
						return reply(Response::Error(502, "invalid_host_reply", "zone host returned an invalid terrain point"));
				return reply(Ok(json{{"zone", zone}, {"instance_id", instance}, {"position", data->at("position")}}));
			}, 10000);
	});

	router.AddSession("GET", "live/positions", auth::kLivePositionsRead, [&s](Request& req, Reply reply) {
		const auto host = req.QueryParam("host").value_or("");
		const auto zone = req.QueryParam("zone").value_or("");
		uint32_t instance = 0;
		if (!LiveHostAllowed(s.live_position_hosts, host)) {
			reply(Response::Error(403, "host_not_allowed", "the zone host is not authorized for live-position reads"));
			return;
		}
		if (host.empty() || host.size() > 64 || !ValidZone(zone) ||
			!ParseU32(req.QueryParam("instance_id").value_or(std::string("0")), instance)) {
			reply(Response::Error(400, "invalid", "host, zone, or instance_id is invalid"));
			return;
		}
		const bool combat = req.QueryParam("combat").value_or("false") == "true";
		if (const auto raw = req.QueryParam("combat"); raw && *raw != "true" && *raw != "false") {
			reply(Response::Error(400, "invalid", "combat must be true or false"));
			return;
		}
		const bool health = req.QueryParam("health").value_or("false") == "true";
		if (const auto raw = req.QueryParam("health"); raw && *raw != "true" && *raw != "false") {
			reply(Response::Error(400, "invalid", "health must be true or false"));
			return;
		}
		if (!s.hosts) {
			reply(Response::Error(503, "host_listener_unavailable", "the zone-host listener is not configured"));
			return;
		}
		s.hosts->Request(host, hs::hosts::op::kZoneLivePositions,
			json{{"zone", zone}, {"instance_id", instance}, {"combat", combat}, {"health", health}},
			[reply = std::move(reply), zone, instance, combat, health](protocol::PendingRequests::Result result) mutable {
				if (!result.answered) {
					reply(Response::Error(504, "host_timeout", result.error.empty() ? "zone host did not answer" : result.error));
					return;
				}
				if (result.status != protocol::Status::Ok) {
					const auto reason_it = result.body.find("reason");
					const auto message_it = result.body.find("message");
					const auto reason = reason_it != result.body.end() && reason_it->is_string() ? reason_it->get<std::string>() : "host_failed";
					const auto message = message_it != result.body.end() && message_it->is_string() ? message_it->get<std::string>() : "zone host refused live positions";
					reply(Response::Error(result.status == protocol::Status::Refused ? 409 : 502, reason, message));
					return;
				}
				const auto data = result.body.find("data");
				if (data == result.body.end() || !data->is_object()) {
					reply(Response::Error(502, "invalid_host_reply", "zone host returned an invalid live-position payload"));
					return;
				}
				const auto status = data->find("status");
				const auto rows = data->find("rows");
				if (status == data->end() || !status->is_string() || status->get<std::string>() != "ok" ||
					rows == data->end()) {
					reply(Response::Error(502, "invalid_host_reply", "zone host returned an invalid live-position payload"));
					return;
				}
				const auto parsed_rows = ws::ParseLivePositionRows(*rows);
				if (!parsed_rows || !ws::LivePositionRowsMatchRequest(*parsed_rows, combat, health)) {
					reply(Response::Error(502, "invalid_host_reply", "zone host returned an invalid live-position payload"));
					return;
				}
				reply(Ok(json{{"zone", zone}, {"instance_id", instance}, {"rows", *rows}}));
			}, 10000);
	});
}
} // namespace hs::control::api
