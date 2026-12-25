#pragma once

#include "common/json/json.hpp"

#include <set>
#include <string>

namespace hs::node {

// '@' cannot occur in a supervisor process name.
inline constexpr char InstallationTarget[] = "@installation";

// Keep supervisor start order. Fail closed during dependency waits, crashes
// and host registration. Never infer a service from its display name.
inline nlohmann::json InstallationMembers(const nlohmann::json& processes)
{
	using json = nlohmann::json;
	json members = json::array();
	std::set<std::string> names;
	bool world = false, zones = false;
	if (!processes.is_array()) return nullptr;
	try {
		for (const auto& p : processes) {
			if (p.at("state") == "stopped") continue;
			auto bin = p.at("bin").get<std::string>();
			bin.erase(0, bin.find_last_of("/\\") + 1);
			if (bin.ends_with(".exe")) bin.resize(bin.size() - 4);
			if (p.at("kind") == "zonehost") {
				if (p.at("host_ready") != true) return nullptr;
				bin = "zonehost";
				zones = true;
			} else if (bin == "world") {
				world = true;
			} else if (bin == "zone" || bin == "zonehost") {
				return nullptr; // unmanaged zone lifecycle
			} else if (bin != "loginserver" && bin != "ucs" && bin != "queryserv") {
				continue;
			}
			const auto name = p.at("name").get<std::string>();
			if (p.at("state") != "running" || p.at("ready") != true || name.empty() || name.size() > 64 ||
			    !names.insert(name).second || members.size() >= 128 ||
			    !p.at("pid").is_number_integer() || p.at("pid") <= 0 || p.at("pid") > INT32_MAX ||
			    !p.at("started_at").is_number_integer() || p.at("started_at") <= 0 || p.at("started_at") > INT64_MAX)
				return nullptr;
			members.push_back({{"name", name}, {"role", bin}, {"pid", p.at("pid")}, {"started_at", p.at("started_at")}});
		}
	} catch (const json::exception&) {
		return nullptr;
	}
	if (!world || !zones) return nullptr;
	return members;
}

} // namespace hs::node
