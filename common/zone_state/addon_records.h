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

// The zone's server add-ons as records (docs/server/zone-state.md 3.10, 5.2 section 20; slice S5-9). The add-on
// host (zone/addon_host.h) fills and applies them; this file is plain data: the records, their encoding, and the add-on
// value format (SerializeValue, zone/addon_sandbox.h) made canonical so the same state always gives the same bytes.
//
// Section 20 holds one record per add-on of the zone, kind 1 (addon), uid = AddonUids(): its name, the version that
// ran, its hs.state (the add-on value format, canonical) or why it could not be saved, its timers (each with the ms
// left against the host's steady clock at the save, so a load rebases them on its own clock), its error count, and
// whether it was disabled (and why). The handlers, commands and exports are not state: a load runs the add-on again
// and calls its on_reload(old_state), the path #addon reload takes (addons.md, Lifecycle).

#include "common/types.h"
#include "common/zone_state/format.h"
#include "common/zone_state/schema.h"

#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace hs::zone_state {

class StateBuilder;

struct AddonTimerRecord {
	std::string name;
	uint64      interval_ms = 0;
	int64       remaining_ms = 0; // due_ms - now at the save (negative: overdue)
	bool        repeat = false;
	std::string data;             // the timer's data, add-on value format (canonical)
	bool operator==(const AddonTimerRecord &) const = default;
};

struct AddonRecord {
	std::string name;
	std::string version;       // the manifest's version text
	std::string state;         // hs.state, add-on value format (canonical); empty when refused
	std::string state_refused; // why hs.state could not be saved ("state.cb is a function, ..."); the load keeps the
	                           // add-on's own state then
	std::vector<AddonTimerRecord> timers; // by name
	uint32      errors = 0;
	bool        disabled = false;
	std::string disabled_why;
	bool operator==(const AddonRecord &) const = default;
};

struct AddonState {
	std::map<std::string, AddonRecord> addons; // by name
	bool operator==(const AddonState &) const = default;
};

// Each add-on's record uid: ContentUid(kKindAddon, low 32 bits of Fnv1a64(name)), the next free id on a collision,
// names in order.
std::map<std::string, uint64> AddonUids(const std::vector<std::string> &names);

// A value of the add-on format (zone/addon_sandbox.cpp: 'n' 't' 'f', 'i' and 'd' with 8 bytes, 's' with a 4-byte
// length, 'T' with a 4-byte count of key, value pairs) with every table's pairs in the order of their keys' bytes, so a
// state that went through a Lua table (whose iteration order is not fixed) gives the same bytes again. False when it
// does not read.
bool CanonicalAddonValue(std::string_view in, std::string &out);

Fields EncodeAddon(const AddonRecord &r);
void AddAddons(StateBuilder &builder, const AddonState &state);
// Reads section 20. False on a malformed record (a field of the wrong wire type, no name, a name twice, a uid that is
// not AddonUids' for its name, a state or timer data that is not a canonical add-on value, a state and a refusal
// both, a timer twice). A kind this build does not know is skipped and named in `skipped`.
bool ReadAddons(const Blob &blob, AddonState &out, std::vector<std::string> &skipped, std::string &error);

// What a load does with one add-on's record (AddonHost::ApplyZoneState). `here`: the record this host would save for
// it now (nullptr: none); `running`: it runs here; `known_here`: this host has it (running, disabled or refused, or in
// its add-ons folder).
enum class AddonLoadAction : uint8 {
	kKeep,    // its record equals what it holds now: left as it is
	kIgnore,  // saved disabled, and this host does not have it: a note only (no phantom disabled add-on)
	kDisable, // saved disabled: disabled here (when running), its saved state kept for #addon enable
	kReload,  // running here: loaded again with the saved state (its own when the save refused it) and timers
	kEnable,  // not running here: enabled, with the saved state when there is one
};
struct AddonLoadPlan {
	AddonLoadAction action = AddonLoadAction::kKeep;
	bool keep_saved_state  = false; // the host's kept state for the add-on becomes the record's state
	bool drop_kept_state   = false; // the host's kept state for the add-on is dropped (the record has none to give:
	                                // an older one left by a Disable here would be stale)
};
AddonLoadPlan DecideAddonLoad(const AddonRecord &r, const AddonRecord *here, bool running, bool known_here);

} // namespace hs::zone_state
