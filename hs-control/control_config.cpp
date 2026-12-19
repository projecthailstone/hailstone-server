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
#include "hs-control/control_config.h"

#include "common/json/json.hpp"

#include "fmt/format.h"
#include "uv.h"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>

namespace hs::control {

namespace {

using nlohmann::json;

void ReadString(const json& block, const char* key, std::string& out, ConfigProblems& problems)
{
	if (!block.contains(key)) {
		return;
	}
	if (!block[key].is_string()) {
		problems.errors.push_back(fmt::format("control.{} must be a string", key));
		return;
	}
	out = block[key].get<std::string>();
}

void ReadBool(const json& block, const char* key, bool& out, ConfigProblems& problems)
{
	if (!block.contains(key)) {
		return;
	}
	if (!block[key].is_boolean()) {
		problems.errors.push_back(fmt::format("control.{} must be true or false", key));
		return;
	}
	out = block[key].get<bool>();
}

void ReadInt(const json& block, const char* key, int min, int max, int& out, ConfigProblems& problems)
{
	if (!block.contains(key)) {
		return;
	}
	const auto& v = block[key];
	if (!v.is_number_integer()) {
		problems.errors.push_back(fmt::format("control.{} must be a whole number", key));
		return;
	}
	const auto n = v.get<long long>();
	if (n < min || n > max) {
		problems.errors.push_back(fmt::format("control.{} must be between {} and {} (it is {})", key, min, max, n));
		return;
	}
	out = static_cast<int>(n);
}

} // namespace

void ParseControlConfig(const std::string& hailstorm_json, ControlConfig& out, ConfigProblems& problems)
{
	if (hailstorm_json.find_first_not_of(" \t\r\n") == std::string::npos) {
		return;
	}
	json root = json::parse(hailstorm_json, nullptr, false);
	if (root.is_discarded() || !root.is_object()) {
		problems.errors.push_back("hailstorm.json is not a JSON object");
		return;
	}
	// content.export_dir (content-registry.md R8, read by world): hs-control only checks that it is not inside the
	// quests repository it commits to (slice M4c). Its other keys are world's.
	if (root.contains("content") && root["content"].is_object() && root["content"].contains("export_dir")) {
		const auto& d = root["content"]["export_dir"];
		if (d.is_string()) {
			out.content_export_dir = d.get<std::string>();
		}
		else {
			problems.errors.push_back("content.export_dir must be a string");
		}
	}
	if (!root.contains("control")) {
		return;
	}
	const auto& block = root["control"];
	if (!block.is_object()) {
		problems.errors.push_back("control must be an object");
		return;
	}

	ReadString(block, "listen", out.listen, problems);
	ReadInt(block, "port", 1, 65535, out.port, problems);
	ReadBool(block, "allow_non_loopback_listen", out.allow_non_loopback_listen, problems);
	ReadString(block, "web_root", out.web_root, problems);
	ReadString(block, "secret_key_file", out.secret_key_file, problems);
	ReadString(block, "quests_git", out.quests_git, problems);
	ReadInt(block, "session_idle_minutes", 1, 24 * 60, out.session_idle_minutes, problems);
	ReadInt(block, "session_max_hours", 1, 24 * 7, out.session_max_hours, problems);
	ReadInt(block, "workers", 1, 64, out.workers, problems);
	ReadString(block, "world_address", out.world_address, problems);
	ReadInt(block, "world_port", 0, 65535, out.world_port, problems);
	ReadBool(block, "debug_hold_delivery", out.debug_hold_delivery, problems);
	ReadString(block, "quest_runner", out.quest_runner, problems);
	ReadString(block, "python", out.python, problems);
	ReadInt(block, "test_timeout_seconds", 10, 3600, out.test_timeout_seconds, problems);
	ReadInt(block, "host_port", 0, 65535, out.host_port, problems);
	ReadString(block, "host_listen", out.host_listen, problems);
	ReadString(block, "sealer_credentials_file", out.sealer_credentials_file, problems);

	static const std::set<std::string> known = {
		"listen", "port", "allow_non_loopback_listen", "web_root", "secret_key_file", "quests_git",
		"session_idle_minutes", "session_max_hours", "workers", "world_address", "world_port",
		"debug_hold_delivery", "quest_runner", "python", "test_timeout_seconds", "host_port", "host_listen",
		"sealer_credentials_file",
	};
	for (auto it = block.begin(); it != block.end(); ++it) {
		if (!known.count(it.key())) {
			problems.warnings.push_back(fmt::format("control.{} is not a known setting: ignored", it.key()));
		}
	}

	if (out.web_root.empty()) {
		problems.errors.push_back("control.web_root must not be empty");
	}
	if (out.secret_key_file.empty()) {
		problems.errors.push_back("control.secret_key_file must not be empty");
	}
	if (out.sealer_credentials_file.empty()) {
		problems.errors.push_back("control.sealer_credentials_file must not be empty");
	}
	if (out.python.empty()) {
		problems.errors.push_back("control.python must not be empty");
	}
}

void LoadControlConfig(const std::string& dir, ControlConfig& out, ConfigProblems& problems)
{
	std::ifstream f(fmt::format("{}/hailstorm.json", dir), std::ifstream::binary);
	if (!f) {
		return;
	}
	std::stringstream ss;
	ss << f.rdbuf();
	ParseControlConfig(ss.str(), out, problems);
}

bool IsIpv6Literal(const std::string& address)
{
	return address.find(':') != std::string::npos;
}

std::string CheckListenAddress(const std::string& address, bool allow_non_loopback)
{
	if (address.empty()) {
		return "the listen address is empty";
	}
	unsigned char buf[16] = {};
	if (IsIpv6Literal(address)) {
		if (uv_inet_pton(AF_INET6, address.c_str(), buf) != 0) {
			return fmt::format("'{}' is not one IP address", address);
		}
		static const unsigned char any[16]      = {};
		static const unsigned char loopback[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
		if (std::memcmp(buf, loopback, 16) == 0) {
			return "";
		}
		if (std::memcmp(buf, any, 16) == 0) {
			return fmt::format("'{}' listens on every address: refused", address);
		}
		if (buf[0] == 0xff) {
			return fmt::format("'{}' is a multicast address", address);
		}
		// ::ffff:a.b.c.d (v4-mapped) and ::a.b.c.d (v4-compatible) carry an IPv4 address; ::ffff:0.0.0.0 would listen
		// on every IPv4 address. Refused: write the IPv4 form, which the IPv4 rules then check.
		static const unsigned char zero12[12] = {};
		static const unsigned char mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
		if (std::memcmp(buf, mapped, 12) == 0 || std::memcmp(buf, zero12, 12) == 0) {
			return fmt::format(
				"'{}' is an IPv4 address in IPv6 form: write it as {}.{}.{}.{}", address, buf[12], buf[13], buf[14],
				buf[15]
			);
		}
	}
	else {
		if (uv_inet_pton(AF_INET, address.c_str(), buf) != 0) {
			return fmt::format("'{}' is not one IP address", address);
		}
		if (buf[0] == 127) {
			return "";
		}
		if (buf[0] == 0 && buf[1] == 0 && buf[2] == 0 && buf[3] == 0) {
			return fmt::format("'{}' listens on every address: refused", address);
		}
		if (buf[0] >= 224) {
			return fmt::format("'{}' is a multicast or broadcast address", address);
		}
	}
	if (!allow_non_loopback) {
		return fmt::format(
			"'{}' is not a loopback address; hs-control listens on loopback only (reach it through an SSH tunnel). "
			"A container whose port is published on the host's 127.0.0.1 sets control.allow_non_loopback_listen",
			address
		);
	}
	return "";
}

std::string ResolveUnder(const std::string& base, const std::string& path)
{
	std::filesystem::path p(path);
	if (p.is_absolute() || base.empty()) {
		return p.lexically_normal().string();
	}
	return (std::filesystem::path(base) / p).lexically_normal().string();
}

} // namespace hs::control
