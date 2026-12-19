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
#include "hs-control/cold_start.h"

namespace hs::control::cold_start {

namespace {

// The file name of a process entry's binary (hs-node reports the full path).
std::string BinName(const nlohmann::json& proc)
{
	const auto bin = proc.value("bin", std::string());
	const auto at  = bin.find_last_of("/\\");
	return at == std::string::npos ? bin : bin.substr(at + 1);
}

} // namespace

bool IsZone(const nlohmann::json& proc)
{
	return proc.is_object() && (proc.value("kind", std::string()) == "zonehost" || BinName(proc) == "zone");
}

bool IsWorld(const nlohmann::json& proc)
{
	return proc.is_object() && BinName(proc) == "world";
}

Plan PlanFrom(const nlohmann::json& j)
{
	Plan plan;
	if (!j.is_object() || !j.contains("nodes") || !j["nodes"].is_array()) {
		return plan;
	}
	for (const auto& n : j["nodes"]) {
		if (!n.is_object()) {
			continue;
		}
		const auto node = n.value("node", std::string());
		const bool has_list = n.contains("processes") && n["processes"].is_array();
		if (!n.value("connected", false) || !n.value("compatible", true)) {
			bool zones = !has_list || n["processes"].empty();
			for (const auto& p : has_list ? n["processes"] : nlohmann::json::array()) {
				zones = zones || IsZone(p);
			}
			if (zones) {
				plan.unreachable.push_back(node);
			}
			continue;
		}
		if (!has_list) {
			continue;
		}
		for (const auto& p : n["processes"]) {
			const auto name = p.is_object() ? p.value("name", std::string()) : std::string();
			if (name.empty()) {
				continue;
			}
			if (IsWorld(p)) {
				plan.worlds.push_back({node, name});
			}
			else if (IsZone(p) && p.value("state", std::string()) == "running") {
				plan.zones.push_back({node, name});
			}
		}
	}
	return plan;
}

bool ParseRequest(const nlohmann::json& body, bool& restart, bool& force, std::string& error)
{
	restart = true;
	force   = false;
	if (!body.is_object()) {
		error = "the body is a JSON object";
		return false;
	}
	if (!body.contains("yes") || !body["yes"].is_boolean() || !body["yes"].get<bool>()) {
		error = "a cold start clears every group, raid, guild online flag, bazaar listing and merchant's sold stock: "
			"send \"yes\": true";
		return false;
	}
	if (body.contains("restart")) {
		if (!body["restart"].is_boolean()) {
			error = "restart is a boolean";
			return false;
		}
		restart = body["restart"].get<bool>();
	}
	if (body.contains("force")) {
		if (!body["force"].is_boolean()) {
			error = "force is a boolean";
			return false;
		}
		force = body["force"].get<bool>();
	}
	for (const auto& [k, v] : body.items()) {
		if (k != "yes" && k != "restart" && k != "force") {
			error = "unknown field " + k;
			return false;
		}
	}
	return true;
}

} // namespace hs::control::cold_start
