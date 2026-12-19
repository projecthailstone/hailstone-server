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

// hailstorm: a fixed-size histogram of whole microseconds for percentiles (slice D5-9: the zone's tick p99 in
// zone/tick_stats.h, hot-patch-ops.md 12.2's measurement). Values below 16 have a bucket each; above, each power of two
// is split into 16 equal buckets, so a percentile is at most 1/16 (6.25 %) above the true value. No allocation; Add is
// a few instructions.

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>

class LatencyHistogram {
public:
	static constexpr int    kSub     = 16; // buckets per power of two (and the exact range below 16)
	static constexpr int    kPowers  = 40; // up to 2^40 us (12 days): anything larger goes in the last bucket
	static constexpr size_t kBuckets = kSub + (kPowers - 4) * kSub;

	void Add(double us)
	{
		const uint64_t v = us <= 0 ? 0 : static_cast<uint64_t>(us);
		++m_counts[Index(v)];
		++m_count;
	}

	uint64_t Count() const { return m_count; }

	void Reset()
	{
		m_counts.fill(0);
		m_count = 0;
	}

	// The smallest bucket bound (in us) that at least q of the values are at or below; 0 without values.
	double Percentile(double q) const
	{
		if (m_count == 0) {
			return 0;
		}
		if (q < 0) q = 0;
		if (q > 1) q = 1;
		uint64_t rank = static_cast<uint64_t>(std::ceil(q * static_cast<double>(m_count)));
		if (rank == 0) rank = 1;
		uint64_t seen = 0;
		for (size_t i = 0; i < kBuckets; ++i) {
			seen += m_counts[i];
			if (seen >= rank) {
				return static_cast<double>(UpperBound(i));
			}
		}
		return static_cast<double>(UpperBound(kBuckets - 1));
	}

	static size_t Index(uint64_t v)
	{
		if (v < kSub) {
			return static_cast<size_t>(v);
		}
		const int p = std::bit_width(v) - 1; // 2^p <= v < 2^(p+1), p >= 4
		if (p >= kPowers) {
			return kBuckets - 1;
		}
		const int      shift = p - 4;
		const uint64_t sub   = (v >> shift) - kSub; // 0..15
		return static_cast<size_t>(kSub + (p - 4) * kSub + sub);
	}

	// The largest value a bucket holds.
	static uint64_t UpperBound(size_t index)
	{
		if (index < static_cast<size_t>(kSub)) {
			return index;
		}
		const size_t   k     = index - kSub;
		const int      p     = static_cast<int>(k / kSub) + 4;
		const uint64_t sub   = k % kSub;
		const int      shift = p - 4;
		return ((kSub + sub + 1) << shift) - 1;
	}

private:
	std::array<uint64_t, kBuckets> m_counts{};
	uint64_t                       m_count = 0;
};
