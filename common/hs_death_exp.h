#pragma once

// The experience a client keeps after a death (zone/attack.cpp, Client::Death). The stock code held the experience in
// an int32: from level 90 on (GetEXPForLevel(90) = 89^3 * 3100 = 2,185,454,900 > INT32_MAX) it went negative, every
// loss was "more than we have" and the character was set to 1 experience, which SetEXP turns into level 1. Found by
// step 4 wave 8 slice W7F: the level 100 test character died in PoNightmare and woke at level 1. These work in 64 bits.

#include <algorithm>
#include <cstdint>

namespace hs {

// With Character:DeathKeepLevel the loss stops at the start of the level the client died at.
inline int64_t DeathLossKeepingLevel(int64_t loss, uint64_t current_exp, uint64_t level_min_exp)
{
	const int64_t into_level = current_exp > level_min_exp ? static_cast<int64_t>(current_exp - level_min_exp) : 0;
	return std::min(loss, into_level);
}

// The experience after losing `loss`: what is left, or 1 when the loss is more than all of it (the stock rule).
inline uint64_t DeathExpAfterLoss(uint64_t current_exp, int64_t loss)
{
	if (loss <= 0) {
		return current_exp;
	}
	const auto l = static_cast<uint64_t>(loss);
	return l > current_exp ? 1 : current_exp - l;
}

// The experience after a resurrection returns `percent` of `rez_exp` (zone/client_process.cpp, OPRezzAnswer, and
// Client::SummonAndRezzAllCorpses with 100). The stock code added it in float and cast to int: from level 90 that
// cast is out of range (INT_MIN on x86-64) and SetEXP stored 2,147,483,648, below level 90's start. A percent outside
// 1..100 or a non-positive rez_exp returns nothing (the stock branches). Capped at the uint32 the profile holds.
inline uint64_t RezExpAfter(uint64_t current_exp, int64_t rez_exp, int percent)
{
	if (rez_exp <= 0 || percent <= 0 || percent > 100) {
		return current_exp;
	}
	const uint64_t back = static_cast<uint64_t>(rez_exp) * static_cast<uint64_t>(percent) / 100;
	return std::min<uint64_t>(current_exp + back, UINT32_MAX);
}

// The loss as the corpse keeps it for a resurrection (an int32 there).
inline int32_t DeathRezExp(int64_t loss)
{
	return static_cast<int32_t>(std::clamp<int64_t>(loss, 0, INT32_MAX));
}

} // namespace hs
