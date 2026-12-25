#include "hs-control/restart_calendar.h"

#include <chrono>
#include <iostream>
#include <limits>

int main()
{
	using namespace std::chrono;
	using namespace hs::control::restarts;
	int failures = 0;
	const auto check = [&](bool pass, const char* description) {
		if (!pass) {
			std::cerr << "FAIL " << description << '\n';
			++failures;
		}
	};
	const auto utc = [](year_month_day date, int hour, int minute) {
		return sys_seconds{sys_days{date} + hours{hour} + minutes{minute}}.time_since_epoch().count();
	};

	check(ValidZone("UTC") && ValidZone("America/New_York"), "IANA zone lookup");
	check(!ValidZone("") && !ValidZone("Local") && !ValidZone("Missing/City"), "invalid zones");
	check(!ValidZone(std::string("UTC\0extra", 9)), "embedded null");
	check(!NextOccurrence("Missing/City", "01:00", {1}, 0), "unknown zone does not use system local time");
	for (const auto* bad : {"", "9:30", "24:00", "00:60", "11:0:", "09000", "2a:00", "12:30:00"}) {
		check(!NextOccurrence("UTC", bad, {0}, 0), "invalid clock");
	}
	for (const auto& bad : std::vector<std::vector<int>>{{}, {-1}, {7}, {1, 0, 1}}) {
		check(!NextOccurrence("UTC", "23:59", bad, 0), "invalid weekdays");
	}
	check(!NextOccurrence("UTC", "12:30", {2}, std::numeric_limits<int64_t>::max()), "upper bound");
	check(!NextOccurrence("UTC", "12:30", {2}, std::numeric_limits<int64_t>::min()), "lower bound");
	check(NextOccurrence("UTC", "00:00", {4}, -1) == 0, "exactly one second ahead");
	check(NextOccurrence("UTC", "00:00", {4}, 0) == 604800, "strictly after");
	check(NextOccurrence("UTC", "00:00", {5, 4}, 1) == 86400, "next selected day");
	check(NextOccurrence("Asia/Kathmandu", "00:15", {0}, utc(2026y/January/3, 18, 29)) ==
	      utc(2026y/January/3, 18, 30), "select by local weekday with fractional offset");

	const std::string ny = "America/New_York";
	check(NextOccurrence(ny, "02:30", {0}, utc(2026y/March/1, 7, 30)) ==
	      utc(2026y/March/15, 6, 30), "skip spring gap when full two-week lookahead needed");
	check(NextOccurrence(ny, "01:30", {0}, utc(2026y/November/1, 5, 29)) ==
	      utc(2026y/November/1, 5, 30), "first fall occurrence");
	check(NextOccurrence(ny, "01:30", {0}, utc(2026y/November/1, 5, 30)) ==
	      utc(2026y/November/8, 6, 30), "do not repeat during fall transition");
	check(NextOccurrence(ny, "01:30", {0}, utc(2026y/November/1, 6, 10)) ==
	      utc(2026y/November/8, 6, 30), "recovery during second fall hour");
	return failures ? 1 : 0;
}
