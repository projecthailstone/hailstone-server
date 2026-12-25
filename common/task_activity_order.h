#pragma once

#include "common/tasks.h"
#include <algorithm>
#include <cstddef>

namespace Tasks {

// World stores rows in vectors while the protocol and the activity evaluator
// use contiguous zero-based positions. Never renumber a persisted objective.
template <typename Rows, typename Id>
bool OrderActivities(Rows& rows, Id id)
{
	if (rows.empty() || rows.size() > MAXACTIVITIESPERTASK) {
		return false;
	}
	std::sort(rows.begin(), rows.end(), [id](const auto& a, const auto& b) { return id(a) < id(b); });
	for (std::size_t i = 0; i < rows.size(); ++i) {
		if (static_cast<std::size_t>(id(rows[i])) != i) {
			return false;
		}
	}
	return true;
}

}
