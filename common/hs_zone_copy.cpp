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
#include "common/hs_zone_copy.h"

#include "common/hs_placement.h"

#include <map>

namespace hs::zone_copy {

std::string JsonStr(const nlohmann::json &j, const char *key)
{
	if (!j.is_object()) {
		return {};
	}
	auto it = j.find(key);
	return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

uint64_t JsonU64(const nlohmann::json &j, const char *key)
{
	if (!j.is_object()) {
		return 0;
	}
	auto it = j.find(key);
	if (it == j.end()) {
		return 0;
	}
	if (it->is_number_unsigned()) {
		return it->get<uint64_t>();
	}
	if (it->is_number_integer()) {
		const auto v = it->get<int64_t>();
		return v < 0 ? 0 : static_cast<uint64_t>(v);
	}
	return 0;
}

namespace {

std::string Str(const nlohmann::json &j, const char *key) { return JsonStr(j, key); }
uint64_t    U64(const nlohmann::json &j, const char *key) { return JsonU64(j, key); }

bool Bool(const nlohmann::json &j, const char *key, bool def = false)
{
	auto it = j.find(key);
	return it != j.end() && it->is_boolean() ? it->get<bool>() : def;
}

} // namespace

std::string Assignment::Key() const
{
	return host + "/" + zone + "@" + std::to_string(instance_id);
}

nlohmann::json AssignmentJson(const Assignment &a)
{
	return nlohmann::json{
		{"op", op::kZoneBackup},
		{"zone", a.zone},
		{"zone_id", a.zone_id},
		{"instance_id", a.instance_id},
		{"backup", a.backup},
		{"address", a.address},
		{"state_port", a.state_port}, {"client_address", a.client_address},
		{"client_local_address", a.client_local_address}, {"owner_address", a.owner_address}, {"owner_port", a.owner_port},
	};
}

bool ParseAssignment(const nlohmann::json &body, Assignment &out, std::string &error)
{
	out = Assignment{};
	if (!body.is_object()) {
		error = "not an object";
		return false;
	}
	out.zone        = Str(body, "zone");
	out.zone_id     = static_cast<uint32_t>(U64(body, "zone_id"));
	out.instance_id = static_cast<uint32_t>(U64(body, "instance_id"));
	out.backup      = Str(body, "backup");
	out.address     = Str(body, "address");
	const uint64_t port = U64(body, "state_port");
	if (out.zone.empty()) {
		error = "no zone";
		return false;
	}
	if (!out.backup.empty() && (out.address.empty() || port == 0 || port > 65535)) {
		error = "a backup without its state link's address and port";
		return false;
	}
	out.client_address = Str(body, "client_address");
	out.client_local_address = Str(body, "client_local_address");
	out.owner_address = Str(body, "owner_address");
	const auto owner_port = U64(body, "owner_port");
	if (owner_port > 65535) {
		error = "invalid owner port";
		return false;
	}
	out.owner_port = static_cast<uint16_t>(owner_port);
	out.state_port = static_cast<uint16_t>(port);
	return true;
}

std::vector<Assignment> Assignments(const nlohmann::json &hosts, const std::vector<hs::placement::Placement> &rows)
{
	std::vector<Assignment> out;
	if (!hosts.is_array()) {
		return out;
	}
	// where each zone runs: (zone, instance) -> connected hosts
	std::map<std::pair<std::string, uint32_t>, std::vector<const nlohmann::json *>> runs;
	std::map<std::string, const nlohmann::json *>                                   by_name;
	for (const auto &h : hosts) {
		if (!h.is_object() || !Bool(h, "connected")) {
			continue;
		}
		by_name[Str(h, "host")] = &h;
		auto zones = h.find("zones");
		if (zones == h.end() || !zones->is_array()) {
			continue;
		}
		for (const auto &z : *zones) {
			if (z.is_object()) {
				runs[{Str(z, "zone"), static_cast<uint32_t>(U64(z, "instance_id"))}].push_back(&h);
			}
		}
	}
	for (const auto &r : rows) {
		auto it = runs.find({r.zone, r.instance_id});
		if (r.zone.empty() || it == runs.end() || it->second.size() != 1) {
			continue;
		}
		const nlohmann::json &from = *it->second.front();
		Assignment            a;
		a.host        = Str(from, "host");
		a.zone        = r.zone;
		a.zone_id     = r.zone_id;
		a.instance_id = r.instance_id;
		auto b = by_name.find(r.backup);
		if (!r.backup.empty() && r.backup != a.host && b != by_name.end()) {
			const nlohmann::json &to = *b->second;
			std::string address = Str(to, "state_address");
			if (address.empty()) {
				address = Str(to, "local_address");
			}
			if (address.empty()) {
				address = Str(to, "address");
			}
			const std::string node = Str(from, "node");
			if (!node.empty() && node == Str(to, "node")) {
				address = "127.0.0.1";
			}
			const uint64_t port = U64(to, "resume_port");
			if (!address.empty() && port != 0 && port <= 65535) {
				a.client_address = Str(to, "address");
				a.client_local_address = Str(to, "local_address");
				a.owner_address = Str(from, "address");
				const auto owner_port = U64(from, "resume_port");
				if (owner_port <= 65535) {
					a.owner_port = static_cast<uint16_t>(owner_port);
				}
				a.backup     = r.backup;
				a.address    = address;
				a.state_port = static_cast<uint16_t>(port);
			}
		}
		out.push_back(std::move(a));
	}
	return out;
}

} // namespace hs::zone_copy
