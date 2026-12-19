#pragma once

// Boot phase timing for Zone::Bootup (docs/server/zone-hosts.md 4.8 and slice H5-1): how long each part of a zone
// boot takes (maps, water, nav, quests, spawns, ...), logged once per boot as one machine-readable line so that
// utils/scripts/hs_boot_timings.sh can collect the ten largest zones. The measurement decides whether a shared map
// format (H5-9m) is needed before crash takeover (zone-state.md S5-20), step5-plan.md question 4.8.
//
// Mark(phase) closes the time since the previous mark (or since construction) and books it to `phase`. A phase
// marked twice adds up; phases keep the order in which they were first marked. The clock is injectable for tests.

#include "fmt/format.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hs {

class BootPhaseTimer {
public:
	using Clock = std::function<int64_t()>; // microseconds, monotonic

	static int64_t SteadyMicros()
	{
		return std::chrono::duration_cast<std::chrono::microseconds>(
			std::chrono::steady_clock::now().time_since_epoch()
		).count();
	}

	explicit BootPhaseTimer(Clock clock = &BootPhaseTimer::SteadyMicros)
		: m_clock(std::move(clock)), m_start(m_clock()), m_last(m_start) {}

	// Books the time since the last mark to `phase` and returns it (microseconds).
	int64_t Mark(std::string_view phase)
	{
		const int64_t now     = m_clock();
		const int64_t elapsed = now > m_last ? now - m_last : 0;
		m_last = now;
		for (auto &p : m_phases) {
			if (p.first == phase) {
				p.second += elapsed;
				return elapsed;
			}
		}
		m_phases.emplace_back(std::string(phase), elapsed);
		return elapsed;
	}

	// Time from construction to the last mark.
	int64_t TotalMicros() const { return m_last - m_start; }

	int64_t PhaseMicros(std::string_view phase) const
	{
		for (const auto &p : m_phases) {
			if (p.first == phase) {
				return p.second;
			}
		}
		return 0;
	}

	const std::vector<std::pair<std::string, int64_t>> &Phases() const { return m_phases; }

	// "total_ms=812.3 cfg=1.2 maps=430.0 ..." in milliseconds with one decimal, phases in first-marked order.
	std::string Summary() const
	{
		std::string out = fmt::format("total_ms={:.1f}", TotalMicros() / 1000.0);
		for (const auto &p : m_phases) {
			out += fmt::format(" {}={:.1f}", p.first, p.second / 1000.0);
		}
		return out;
	}

private:
	Clock                                     m_clock;
	int64_t                                   m_start;
	int64_t                                   m_last;
	std::vector<std::pair<std::string, int64_t>> m_phases;
};

} // namespace hs
