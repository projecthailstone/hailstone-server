#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace hs::control::restarts {

bool ValidZone(const std::string& timezone);

// Next HH:MM on the selected local weekdays (Sunday = 0), strictly after
// the supplied Unix second. Missing local times are skipped and repeated
// times count only once, at their first occurrence. Invalid inputs fail closed.
std::optional<int64_t> NextOccurrence(
	const std::string& timezone, const std::string& clock, const std::vector<int>& days, int64_t after
);

} // namespace hs::control::restarts
