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
#include "common/zone_state/addon_records.h"

#include "common/zone_state/zone_records.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fmt/format.h>
#include <set>
#include <utility>

namespace hs::zone_state {

namespace {

constexpr int kMaxAddonDepth = 66; // as DeserializeValue reads them

struct Canon {
	std::string_view in;

	bool U32(uint32 &v)
	{
		if (in.size() < 4) {
			return false;
		}
		v = 0;
		for (int i = 0; i < 4; ++i) {
			v |= static_cast<uint32>(static_cast<uint8>(in[i])) << (8 * i);
		}
		in.remove_prefix(4);
		return true;
	}

	static void PutU32(std::string &out, uint32 v)
	{
		for (int i = 0; i < 4; ++i) {
			out.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
		}
	}

	// One value, canonical, appended to `out`. `key`: it is a table key (not nil, not NaN).
	bool Value(std::string &out, int depth, bool key = false)
	{
		if (in.empty() || depth > kMaxAddonDepth) {
			return false;
		}
		const char tag = in.front();
		in.remove_prefix(1);
		switch (tag) {
			case 'n':
				if (key) {
					return false;
				}
				out.push_back(tag);
				return true;
			case 't':
			case 'f': out.push_back(tag); return true;
			case 'i':
			case 'd': {
				if (in.size() < 8) {
					return false;
				}
				if (tag == 'd' && key) {
					uint64 bits = 0;
					for (int i = 0; i < 8; ++i) {
						bits |= static_cast<uint64>(static_cast<uint8>(in[i])) << (8 * i);
					}
					double d;
					std::memcpy(&d, &bits, sizeof(d));
					if (std::isnan(d)) {
						return false;
					}
				}
				out.push_back(tag);
				out.append(in.substr(0, 8));
				in.remove_prefix(8);
				return true;
			}
			case 's': {
				uint32 len = 0;
				if (!U32(len) || in.size() < len) {
					return false;
				}
				out.push_back(tag);
				PutU32(out, len);
				out.append(in.substr(0, len));
				in.remove_prefix(len);
				return true;
			}
			case 'T': {
				if (key) {
					return false;
				}
				uint32 count = 0;
				if (!U32(count) || count > in.size()) {
					return false;
				}
				std::vector<std::pair<std::string, std::string>> pairs;
				pairs.reserve(count);
				for (uint32 i = 0; i < count; ++i) {
					std::pair<std::string, std::string> p;
					if (!Value(p.first, depth + 1, true) || !Value(p.second, depth + 1)) {
						return false;
					}
					pairs.push_back(std::move(p));
				}
				std::sort(pairs.begin(), pairs.end());
				for (size_t i = 1; i < pairs.size(); ++i) {
					if (pairs[i].first == pairs[i - 1].first) {
						return false; // a key twice
					}
				}
				out.push_back(tag);
				PutU32(out, count);
				for (const auto &[k, v] : pairs) {
					out += k;
					out += v;
				}
				return true;
			}
			default: return false;
		}
	}
};

bool IsCanonical(std::string_view v)
{
	std::string c;
	return CanonicalAddonValue(v, c) && c == v;
}

bool DecodeAddon(const FieldView &v, AddonRecord &r, std::string &error)
{
	r = AddonRecord{};
	r.name          = std::string(v.Bytes(kTagAddonName));
	r.version       = std::string(v.Bytes(kTagAddonVersion));
	r.state         = std::string(v.Bytes(kTagAddonState));
	r.state_refused = std::string(v.Bytes(kTagAddonStateRefused));
	r.errors        = static_cast<uint32>(v.U(kTagAddonErrors));
	r.disabled      = v.B(kTagAddonDisabled);
	r.disabled_why  = std::string(v.Bytes(kTagAddonDisabledWhy));
	if (v.wire_error()) {
		error = "an addon field has the wrong wire type";
		return false;
	}
	if (r.name.empty()) {
		error = "an addon has no name";
		return false;
	}
	if (!r.state.empty() && !r.state_refused.empty()) {
		error = "addon " + r.name + " has both a state and a refusal";
		return false;
	}
	if (!r.state.empty() && !IsCanonical(r.state)) {
		error = "addon " + r.name + ": its state is not a canonical add-on value";
		return false;
	}
	std::vector<FieldView::NestedRecord> raw;
	if (!v.Nested(kTagAddonTimers, raw)) {
		error = "addon " + r.name + ": its timers are not a nested list";
		return false;
	}
	std::set<std::string> names;
	for (const auto &n : raw) {
		if (n.kind != kKindAddonTimer) {
			error = fmt::format("addon {}: a timer of kind {}", r.name, n.kind);
			return false;
		}
		FieldView t;
		if (!t.Parse(n.fields, error, 1)) {
			return false;
		}
		AddonTimerRecord x;
		x.name         = std::string(t.Bytes(kTagAddonTimerName));
		x.interval_ms  = t.U(kTagAddonTimerIntervalMs);
		x.remaining_ms = t.S(kTagAddonTimerRemainingMs);
		x.repeat       = t.B(kTagAddonTimerRepeat);
		x.data         = std::string(t.Bytes(kTagAddonTimerData));
		if (t.wire_error()) {
			error = "an addon timer field has the wrong wire type";
			return false;
		}
		if (!names.insert(x.name).second) {
			error = "addon " + r.name + ": timer " + x.name + " is there twice";
			return false;
		}
		if (!x.data.empty() && !IsCanonical(x.data)) {
			error = "addon " + r.name + ": timer " + x.name + "'s data is not a canonical add-on value";
			return false;
		}
		r.timers.push_back(std::move(x));
	}
	return true;
}

} // namespace

std::map<std::string, uint64> AddonUids(const std::vector<std::string> &names)
{
	std::vector<std::string> sorted = names;
	std::sort(sorted.begin(), sorted.end());
	sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());
	std::map<std::string, uint64> out;
	std::set<uint32> used;
	for (const auto &n : sorted) {
		uint32 id = static_cast<uint32>(Fnv1a64(n));
		while (!used.insert(id).second) {
			++id;
		}
		out[n] = ContentUid(kKindAddon, id);
	}
	return out;
}

bool CanonicalAddonValue(std::string_view in, std::string &out)
{
	out.clear();
	Canon c{in};
	if (!c.Value(out, 0) || !c.in.empty()) {
		out.clear();
		return false;
	}
	return true;
}

Fields EncodeAddon(const AddonRecord &r)
{
	Fields f;
	f.Bytes(kTagAddonName, r.name)
		.BytesIf(kTagAddonVersion, r.version, "")
		.BytesIf(kTagAddonState, r.state, "")
		.BytesIf(kTagAddonStateRefused, r.state_refused, "");
	if (!r.timers.empty()) {
		NestedList l;
		for (const auto &t : r.timers) {
			Fields x;
			x.Bytes(kTagAddonTimerName, t.name)
				.VarintIf(kTagAddonTimerIntervalMs, t.interval_ms, 0)
				.SintIf(kTagAddonTimerRemainingMs, t.remaining_ms, 0)
				.BoolIf(kTagAddonTimerRepeat, t.repeat, false)
				.BytesIf(kTagAddonTimerData, t.data, "");
			l.Add(kKindAddonTimer, x);
		}
		f.Nested(kTagAddonTimers, l);
	}
	f.VarintIf(kTagAddonErrors, r.errors, 0)
		.BoolIf(kTagAddonDisabled, r.disabled, false)
		.BytesIf(kTagAddonDisabledWhy, r.disabled_why, "");
	return f;
}

void AddAddons(StateBuilder &b, const AddonState &s)
{
	std::vector<std::string> names;
	for (const auto &[n, r] : s.addons) {
		names.push_back(n);
	}
	const auto uids = AddonUids(names);
	for (const auto &[n, r] : s.addons) {
		b.Add(kSectionAddons, uids.at(n), kKindAddon, EncodeAddon(r));
	}
}

bool ReadAddons(const Blob &blob, AddonState &out, std::vector<std::string> &skipped, std::string &error)
{
	out = AddonState{};
	std::map<std::string, uint64> uid_of;
	for (const auto &section : blob.sections) {
		if (section.id != kSectionAddons) {
			continue;
		}
		for (const auto &rec : section.records) {
			if (rec.op == kOpUidSet) {
				continue;
			}
			if (rec.op != kOpUpsert) {
				error = "a full holds a remove in section addons";
				return false;
			}
			const std::string where = fmt::format("addon uid {:#x} kind {}", rec.uid, rec.kind);
			if (rec.kind != kKindAddon) {
				skipped.push_back(where + " (a kind this build does not know)");
				continue;
			}
			FieldView v;
			std::string e;
			AddonRecord r;
			if (!v.Parse(rec.fields, e) || !DecodeAddon(v, r, e)) {
				error = where + ": " + e;
				return false;
			}
			if (out.addons.count(r.name)) {
				error = where + ": addon " + r.name + " is there twice";
				return false;
			}
			uid_of[r.name] = rec.uid;
			out.addons[r.name] = std::move(r);
		}
	}
	std::vector<std::string> names;
	for (const auto &[n, u] : uid_of) {
		names.push_back(n);
	}
	const auto expect = AddonUids(names);
	for (const auto &[n, u] : uid_of) {
		if (expect.at(n) != u) {
			error = fmt::format("addon {} is at uid {:#x}, not {:#x}", n, u, expect.at(n));
			out = AddonState{};
			return false;
		}
	}
	return true;
}

AddonLoadPlan DecideAddonLoad(const AddonRecord &r, const AddonRecord *here, bool running, bool known_here)
{
	AddonLoadPlan p;
	if (here && *here == r) {
		p.action = AddonLoadAction::kKeep;
		return p;
	}
	if (r.disabled) {
		if (!running && !known_here) {
			p.action = AddonLoadAction::kIgnore;
			return p;
		}
		p.action           = AddonLoadAction::kDisable;
		p.keep_saved_state = !r.state.empty();
		p.drop_kept_state  = r.state.empty();
		return p;
	}
	if (running) {
		p.action = AddonLoadAction::kReload;
		return p;
	}
	p.action           = AddonLoadAction::kEnable;
	p.keep_saved_state = r.state_refused.empty();
	p.drop_kept_state  = !r.state_refused.empty();
	return p;
}

} // namespace hs::zone_state
