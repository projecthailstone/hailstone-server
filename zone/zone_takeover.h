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

// A crash takeover's zone-thread side (docs/server/zone-state.md 9.2, 9.4; slice S5-20). The backup host's
// coordinator (zone/zone_takeover_host.cpp) boots the zone as a frozen shadow (S5-17's boot) and, once it is up, runs
// Run on its zone thread (an Exec at the tick boundary). Run, in order:
//   1. the epoch: E -> E+1 only WHERE epoch = E (and the lease has passed, when hs-control decided on the lease alone)
//      (ZoneOwner::TakeForTakeover); from here the old owner's zone writes are refused (its epoch is stale)
//   2. the leases: every held hs_character_online row of the zone moves to this host's holder (TakeoverLeases), so
//      the old owner's character writes are refused too; each held row's save_seq is read for step 4
//   3. the load: the copy (S5-19's record map, as a full) with LoadKind kTakeover (LoadForTakeover): trades and offers
//      cancelled, the players who are not here held for their resume or zone-in with references to them parked; then
//      the new uid era (rule 1)
//   4. the held players' lease save_seqs (TakeoverUsesRecord at their resume: the copy's soft fields or the DB's)
//   5. hs_zone_effects above the copy's seq applied and the reward credits armed (hs::effects::Restore)
//   6. the owner (zone_move_z::TakenOver: claimed with world) and zone.resumed ("takeover")
// The coordinator then resumes the zone. A failure before step 3 leaves the zone unloaded: the coordinator stops it.

#include "common/types.h"

#include <string>
#include <vector>

namespace hs::zone_takeover_z {

struct Outcome {
	bool        ok = false;
	std::string why;
	uint64      seq      = 0;
	uint64      epoch    = 0;
	uint32      uid_era  = 0;
	uint64      digest   = 0;
	uint32      players  = 0;
	uint32      leases_moved = 0;
	uint32      leases_held  = 0;
	uint32      effects  = 0;
	uint32      credits  = 0;
	uint64      take_ms  = 0;
	uint64      load_ms  = 0;
	std::string fidelity;
	std::vector<std::string> notes;
};
Outcome Run(const std::string &blob, uint64 expected_epoch, bool require_expired,
	const std::string &mode = {}, const std::string &recent = {});

} // namespace hs::zone_takeover_z
