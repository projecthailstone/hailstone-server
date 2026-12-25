#pragma once

#include "common/json/json.hpp"

#include <cstdint>
#include <string>
#include <string_view>

namespace hs::node {

// On both sides of the node link, keep only bounded host facts intended for cluster operators.
// Negative uptime and nonpositive CPU counts mean unavailable; process_count may be zero.
inline nlohmann::json LinuxSystem(std::string_view release, std::string_view arch, int64_t uptime_s, long cpu_count,
	                               std::string_view platform = {}, std::string_view platform_version = {},
	                               long process_count = -1)
{
	nlohmann::json result{{"os", "Linux"}};
	if (uptime_s >= 0) result["uptime_s"] = uptime_s;
	if (cpu_count > 0) result["cpu_count"] = cpu_count;
	if (process_count >= 0 && process_count <= (1 << 20)) result["process_count"] = process_count;
	const auto safe = [](std::string_view value, bool version) {
		if (value.empty() || value.size() > 64) return false;
		for (const unsigned char c : value) {
			const bool alphanumeric = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
			if (!alphanumeric && c != '.' && c != '_' && c != '-' && !(version && c == '+')) return false;
		}
		return true;
	};
	if (safe(platform, false)) result["platform"] = platform;
	if (safe(platform_version, true)) result["platform_version"] = platform_version;
	for (const auto* known : {"x86_64", "aarch64", "armv7l", "i686", "riscv64", "ppc64le", "s390x"}) {
		if (arch == known) {
			result["arch"] = known;
			break;
		}
	}

	// Local kernel suffixes can include site names. Keep only major.minor[.patch].
	size_t pos = 0;
	for (int part = 0; part < 3; ++part) {
		const size_t start = pos;
		while (pos < release.size() && release[pos] >= '0' && release[pos] <= '9') ++pos;
		if (pos == start || pos - start > 5) break;
		if (part >= 1) result["kernel"] = std::string(release.substr(0, pos));
		if (pos == release.size() || release[pos] != '.') break;
		++pos;
	}
	return result;
}

} // namespace hs::node
