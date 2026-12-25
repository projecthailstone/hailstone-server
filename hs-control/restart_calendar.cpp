#include "hs-control/restart_calendar.h"

#include <array>
#include <chrono>
#include <stdexcept>

namespace hs::control::restarts {

namespace {

const std::chrono::time_zone* FindZone(const std::string& timezone)
{
	if (timezone.empty() || timezone == "Local" || timezone.find('\0') != std::string::npos) {
		return nullptr;
	}
	try {
		return std::chrono::locate_zone(timezone);
	} catch (const std::runtime_error&) {
		return nullptr;
	}
}

} // namespace

bool ValidZone(const std::string& timezone)
{
	return FindZone(timezone) != nullptr;
}

std::optional<int64_t> NextOccurrence(
	const std::string& timezone, const std::string& clock, const std::vector<int>& days, int64_t after
)
{
	using namespace std::chrono;
	// Keep untrusted timestamps in the calendar range before adding offsets.
	const auto start = sys_seconds{seconds{after}};
	if (start < sys_days{year{1}/January/1} || start >= sys_days{year{10000}/January/1}) {
		return std::nullopt;
	}
	const auto digit = [](char c) { return c >= '0' && c <= '9'; };
	if (clock.size() != 5 || clock[2] != ':' || !digit(clock[0]) || !digit(clock[1]) ||
	    !digit(clock[3]) || !digit(clock[4]) || days.empty() || days.size() > 7) {
		return std::nullopt;
	}
	const auto hh = (clock[0] - '0') * 10 + clock[1] - '0';
	const auto mm = (clock[3] - '0') * 10 + clock[4] - '0';
	if (hh > 23 || mm > 59) {
		return std::nullopt;
	}

	std::array<bool, 7> selected{};
	for (int d : days) {
		if (d < 0 || d > 6 || selected[d]) {
			return std::nullopt;
		}
		selected[d] = true;
	}

	const auto* zone = FindZone(timezone);
	if (!zone) {
		return std::nullopt;
	}
	try {
		const auto today = floor<std::chrono::days>(zone->to_local(start));
		// A weekly restart may miss the first selected day during spring forward.
		for (int offset = 0; offset <= 14; ++offset) {
			const auto day = today + std::chrono::days{offset};
			if (!selected[weekday{day}.c_encoding()]) {
				continue;
			}
			const auto local = day + hours{hh} + minutes{mm};
			const auto info = zone->get_info(local);
			if (info.result == local_info::nonexistent) {
				continue;
			}
			// Use the pre-transition offset even if the first occurrence has passed.
			const auto candidate = sys_seconds{local.time_since_epoch() - info.first.offset};
			if (candidate > start && candidate < sys_days{year{10000}/January/1}) {
				return candidate.time_since_epoch().count();
			}
		}
	} catch (const std::runtime_error&) {
		return std::nullopt;
	}
	return std::nullopt;
}

} // namespace hs::control::restarts
