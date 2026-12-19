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
#pragma once

// Tick time of the zone loop (docs/server/zone-hosts.md H5-3a: "tick time on qeynos2 with 1 player ... within
// 2 % of before"). Off unless the environment sets HS_TICK_STATS to a period in seconds; then the zone logs one line
// per period:
//   HS_TICK zone=qeynos2 ticks=1875 avg_us=112.4 max_us=2310 p99_us=415
// covering the ticks of the period (a sleeping process logs zone=-). utils/hosts/smoke/h5_3a_ticks.sh compares two
// runs of these lines. p99_us (slice D5-9, hot-patch-ops.md 12.2: tick time before and after strict durability;
// utils/db/d5_9_ticks.sh) is the 99th percentile of the period's ticks, at most 6.25 % high (common/latency_histogram.h);
// it comes last so readers of the older fields are unchanged.

#include "common/eqemu_logsys.h"
#include "common/latency_histogram.h"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <string>

class TickStats {
public:
	TickStats()
	{
		if (const char *env = std::getenv("HS_TICK_STATS")) {
			const long seconds = std::strtol(env, nullptr, 10);
			if (seconds > 0) {
				m_period = std::chrono::seconds(seconds);
			}
		}
		m_window_start = Clock::now();
	}

	bool On() const { return m_period.count() > 0; }

	void Begin()
	{
		if (On()) {
			m_begin = Clock::now();
		}
	}

	// after the tick; zone_name is the zone's short name, or empty while sleeping
	void End(const char *zone_name)
	{
		if (!On()) {
			return;
		}
		const auto now = Clock::now();
		const auto us  = std::chrono::duration_cast<std::chrono::nanoseconds>(now - m_begin).count() / 1000.0;
		++m_ticks;
		m_total_us += us;
		if (us > m_max_us) {
			m_max_us = us;
		}
		m_hist.Add(us);
		if (now - m_window_start >= m_period) {
			LogInfo(
				"HS_TICK zone={} ticks={} avg_us={:.1f} max_us={:.0f} p99_us={:.0f}",
				zone_name && *zone_name ? zone_name : "-",
				m_ticks,
				m_ticks ? m_total_us / m_ticks : 0.0,
				m_max_us,
				m_hist.Percentile(0.99)
			);
			m_hist.Reset();
			m_ticks        = 0;
			m_total_us     = 0;
			m_max_us       = 0;
			m_window_start = now;
		}
	}

private:
	using Clock = std::chrono::steady_clock;

	std::chrono::seconds m_period{0};
	Clock::time_point    m_window_start{};
	Clock::time_point    m_begin{};
	uint64_t             m_ticks    = 0;
	double               m_total_us = 0;
	double               m_max_us   = 0;
	LatencyHistogram     m_hist;
};
