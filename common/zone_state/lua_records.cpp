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
#include "common/zone_state/lua_records.h"

#include "common/zone_state/zone_records.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fmt/format.h>
#include <set>

namespace hs::zone_state {

namespace {

constexpr int kMaxValueDepth = 64; // as the capture writes them (zone/zone_state_lua_capture.cpp)

// Reads one value of the format in lua_records.h, without Lua. `text`, when given, gets a description.
struct ValueReader {
	std::string_view in;
	size_t           tables = 0; // tables written so far in the script (ids 1..tables)
	std::string      error;
	std::string     *text = nullptr;
	size_t           max_items = 8;

	bool Fail(std::string e)
	{
		if (error.empty()) {
			error = std::move(e);
		}
		return false;
	}

	void Put(std::string_view s)
	{
		if (text) {
			text->append(s);
		}
	}

	bool String(std::string &out)
	{
		uint64 len = 0;
		if (!GetVarint(in, len) || len > in.size()) {
			return Fail("a string's length runs past the end");
		}
		out.assign(in.substr(0, static_cast<size_t>(len)));
		in.remove_prefix(static_cast<size_t>(len));
		return true;
	}

	// kind: the value's tag byte, for the caller (a key's type, a metatable's).
	bool Value(int depth, char *kind = nullptr)
	{
		if (depth > kMaxValueDepth + 1) {
			return Fail("values nest too deep");
		}
		if (in.empty()) {
			return Fail("a value runs past the end");
		}
		const char tag = in.front();
		in.remove_prefix(1);
		if (kind) {
			*kind = tag;
		}
		switch (tag) {
			case 'n': Put("nil"); return true;
			case 'f': Put("false"); return true;
			case 't': Put("true"); return true;
			case 'i': {
				uint64 v = 0;
				if (!GetVarint(in, v)) {
					return Fail("an integer does not read");
				}
				Put(std::to_string(UnZigZag(v)));
				return true;
			}
			case 'd': {
				if (in.size() < 8) {
					return Fail("a float runs past the end");
				}
				uint64 bits = 0;
				for (int i = 0; i < 8; ++i) {
					bits |= static_cast<uint64>(static_cast<uint8>(in[i])) << (8 * i);
				}
				in.remove_prefix(8);
				double d;
				std::memcpy(&d, &bits, sizeof(d));
				Put(fmt::format("{}", d));
				return true;
			}
			case 's': {
				std::string s;
				if (!String(s)) {
					return false;
				}
				Put("\"" + s + "\"");
				return true;
			}
			case 'T':
			case 'U': {
				uint64 count = 0;
				if (!GetVarint(in, count) || count > in.size()) {
					return Fail("a table's count does not read");
				}
				const size_t id = ++tables;
				Put(fmt::format("#{}{{", id));
				for (uint64 i = 0; i < count; ++i) {
					if (i == max_items) {
						Put(",...");
					}
					std::string *saved = text;
					if (i >= max_items) {
						text = nullptr;
					} else if (i > 0) {
						Put(",");
					}
					char k = 0;
					if (!Value(depth + 1, &k)) {
						text = saved;
						return false;
					}
					if (k != 'f' && k != 't' && k != 'i' && k != 'd' && k != 's') {
						text = saved;
						return Fail(fmt::format("table #{} has a key of tag '{}'", id, k));
					}
					Put("=");
					if (!Value(depth + 1)) {
						text = saved;
						return false;
					}
					text = saved;
				}
				Put("}");
				if (tag == 'U') {
					Put(" mt ");
					char m = 0;
					if (!Value(depth + 1, &m)) {
						return false;
					}
					if (m != 'T' && m != 'U' && m != 'R' && m != 'M' && m != 'G') {
						return Fail(fmt::format("table #{} has a metatable of tag '{}'", id, m));
					}
				}
				return true;
			}
			case 'R': {
				uint64 id = 0;
				if (!GetVarint(in, id)) {
					return Fail("a back-reference does not read");
				}
				if (id == 0 || id > tables) {
					return Fail(fmt::format("a back-reference to table #{}, written are {}", id, tables));
				}
				Put(fmt::format("@{}", id));
				return true;
			}
			case 'O': {
				uint64 cls = 0, entity = 0, character = 0;
				if (!GetVarint(in, cls) || !GetVarint(in, entity) || in.size() < 8) {
					return Fail("a quest object does not read");
				}
				uint64 uid = 0;
				for (int i = 0; i < 8; ++i) {
					uid |= static_cast<uint64>(static_cast<uint8>(in[i])) << (8 * i);
				}
				in.remove_prefix(8);
				if (!GetVarint(in, character)) {
					return Fail("a quest object does not read");
				}
				if (cls < 1 || cls > 7 || entity > 0xffff || character > 0xffffffffull) {
					return Fail(fmt::format("a quest object of class {} entity {}", cls, entity));
				}
				Put(fmt::format("<{} {} uid {:#x}{}>", LuaObjectClassName(static_cast<LuaObjectClass>(cls)), entity, uid,
					character ? fmt::format(" character {}", character) : std::string()));
				return true;
			}
			case 'F':
			case 'M':
			case 'G': {
				std::string s;
				if (!String(s)) {
					return false;
				}
				if (tag != 'F') {
					std::replace(s.begin(), s.end(), '\0', '.'); // a table inside a module or global: its key path
				}
				Put(tag == 'F' ? "fn:" + s : tag == 'M' ? "module:" + s : "_G" + (s.empty() ? s : "." + s));
				return true;
			}
			default:
				return Fail(fmt::format("unknown value tag {:#04x}", static_cast<uint8>(tag)));
		}
	}
};

bool WireOk(const FieldView &v, const char *what, std::string &error)
{
	if (v.wire_error()) {
		error = std::string("a ") + what + " field has the wrong wire type";
		return false;
	}
	return true;
}

bool ParseList(const FieldView &v, uint32 tag, uint32 kind, std::vector<FieldView> &out, std::string &error)
{
	out.clear();
	std::vector<FieldView::NestedRecord> raw;
	if (!v.Nested(tag, raw)) {
		error = "tag " + std::to_string(tag) + " is not a nested list";
		return false;
	}
	for (const auto &r : raw) {
		if (r.kind != kind) {
			error = "tag " + std::to_string(tag) + " holds a record of kind " + std::to_string(r.kind) + ", not " +
				std::to_string(kind);
			return false;
		}
		FieldView e;
		if (!e.Parse(r.fields, error, 1)) {
			return false;
		}
		out.push_back(std::move(e));
	}
	return true;
}

bool DecodeScript(const FieldView &v, LuaScriptRecord &r, std::string &error)
{
	r = LuaScriptRecord{};
	r.package  = std::string(v.Bytes(kTagLuaScriptPackage));
	r.filename = std::string(v.Bytes(kTagLuaScriptFilename));
	r.checksum = v.Fixed64(kTagLuaScriptChecksum);
	if (!WireOk(v, "lua script", error)) {
		return false;
	}
	if (r.package.empty()) {
		error = "a lua script has no package name";
		return false;
	}
	std::vector<FieldView> list;
	if (!ParseList(v, kTagLuaScriptEntries, kKindLuaEntry, list, error)) {
		return false;
	}
	for (const auto &e : list) {
		LuaEntry x;
		const uint64 kind = e.U(kTagLuaEntryKind, 1);
		if (kind != 1 && kind != 2) {
			error = "a lua entry of kind " + std::to_string(kind);
			return false;
		}
		x.kind     = static_cast<LuaEntryKind>(kind);
		x.function = std::string(e.Bytes(kTagLuaEntryFunction));
		x.name     = std::string(e.Bytes(kTagLuaEntryName));
		x.value    = std::string(e.Bytes(kTagLuaEntryValue));
		if (!WireOk(e, "lua entry", error)) {
			return false;
		}
		if (x.value.empty()) {
			error = "lua entry " + x.name + " has no value";
			return false;
		}
		r.entries.push_back(std::move(x));
	}
	if (!ParseList(v, kTagLuaScriptRefused, kKindLuaRefusal, list, error)) {
		return false;
	}
	for (const auto &e : list) {
		LuaRefusal x;
		x.cause = std::string(e.Bytes(kTagLuaRefusalCause));
		x.where = std::string(e.Bytes(kTagLuaRefusalWhere));
		if (!WireOk(e, "lua refusal", error)) {
			return false;
		}
		r.refused.push_back(std::move(x));
	}
	if (!r.entries.empty() && !r.refused.empty()) {
		error = "lua script " + r.package + " has both entries and refusals";
		return false;
	}
	return CheckLuaValues(r, error);
}

bool DecodeEncounter(const FieldView &v, LuaEncounterRecord &r, std::string &error)
{
	r = LuaEncounterRecord{};
	r.name     = std::string(v.Bytes(kTagLuaEncounterName));
	r.filename = std::string(v.Bytes(kTagLuaEncounterFilename));
	r.checksum = v.Fixed64(kTagLuaEncounterChecksum);
	if (!WireOk(v, "lua encounter", error)) {
		return false;
	}
	if (r.name.empty()) {
		error = "a lua encounter has no name";
		return false;
	}
	std::vector<FieldView> list;
	if (!ParseList(v, kTagLuaEncounterRegistrations, kKindLuaRegistration, list, error)) {
		return false;
	}
	for (const auto &e : list) {
		LuaRegistration x;
		x.target   = std::string(e.Bytes(kTagLuaRegistrationTarget));
		x.event    = static_cast<uint32>(e.U(kTagLuaRegistrationEvent));
		x.function = std::string(e.Bytes(kTagLuaRegistrationFunction));
		x.position = static_cast<uint32>(e.U(kTagLuaRegistrationPosition));
		if (!WireOk(e, "lua registration", error)) {
			return false;
		}
		if (x.target.empty()) {
			error = "a registration of encounter " + r.name + " has no target";
			return false;
		}
		ValueReader rd;
		rd.in = x.function;
		char tag = 0;
		if (!rd.Value(0, &tag) || !rd.in.empty() || (tag != 'F' && tag != 'G' && tag != 'M')) {
			error = "a registration of encounter " + r.name + " on " + x.target + " does not name a function";
			return false;
		}
		r.registrations.push_back(std::move(x));
	}
	if (!ParseList(v, kTagLuaEncounterRefused, kKindLuaRefusal, list, error)) {
		return false;
	}
	for (const auto &e : list) {
		LuaRefusal x;
		x.cause = std::string(e.Bytes(kTagLuaRefusalCause));
		x.where = std::string(e.Bytes(kTagLuaRefusalWhere));
		if (!WireOk(e, "lua refusal", error)) {
			return false;
		}
		r.refused.push_back(std::move(x));
	}
	if (!r.registrations.empty() && !r.refused.empty()) {
		error = "lua encounter " + r.name + " has both registrations and refusals";
		return false;
	}
	return true;
}

std::map<std::string, uint64> KindUids(uint32 kind, const std::vector<std::string> &names)
{
	std::vector<std::string> sorted = names;
	std::sort(sorted.begin(), sorted.end());
	sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());
	std::map<std::string, uint64> out;
	std::set<uint32> used;
	for (const auto &p : sorted) {
		uint32 id = static_cast<uint32>(Fnv1a64(p));
		while (!used.insert(id).second) {
			++id;
		}
		out[p] = ContentUid(kind, id);
	}
	return out;
}

} // namespace

const char *LuaObjectClassName(LuaObjectClass c)
{
	switch (c) {
		case LuaObjectClass::kMob: return "Mob";
		case LuaObjectClass::kClient: return "Client";
		case LuaObjectClass::kNpc: return "NPC";
		case LuaObjectClass::kCorpse: return "Corpse";
		case LuaObjectClass::kBot: return "Bot";
		case LuaObjectClass::kMerc: return "Merc";
		case LuaObjectClass::kEntityList: return "EntityList";
	}
	return "?";
}

uint64 LuaChecksum(std::string_view bytes)
{
	return Fnv1a64(bytes);
}

std::map<std::string, uint64> LuaScriptUids(const std::vector<std::string> &packages)
{
	return KindUids(kKindLuaScript, packages);
}

std::map<std::string, uint64> LuaEncounterUids(const std::vector<std::string> &names)
{
	return KindUids(kKindLuaEncounter, names);
}

Fields EncodeLuaScript(const LuaScriptRecord &r)
{
	Fields f;
	f.Bytes(kTagLuaScriptPackage, r.package)
		.BytesIf(kTagLuaScriptFilename, r.filename, "")
		.Fixed64(kTagLuaScriptChecksum, r.checksum);
	if (!r.entries.empty()) {
		NestedList l;
		for (const auto &e : r.entries) {
			Fields x;
			x.VarintIf(kTagLuaEntryKind, static_cast<uint8>(e.kind), 1)
				.BytesIf(kTagLuaEntryFunction, e.function, "")
				.BytesIf(kTagLuaEntryName, e.name, "")
				.Bytes(kTagLuaEntryValue, e.value);
			l.Add(kKindLuaEntry, x);
		}
		f.Nested(kTagLuaScriptEntries, l);
	}
	if (!r.refused.empty()) {
		NestedList l;
		for (const auto &e : r.refused) {
			Fields x;
			x.BytesIf(kTagLuaRefusalCause, e.cause, "").BytesIf(kTagLuaRefusalWhere, e.where, "");
			l.Add(kKindLuaRefusal, x);
		}
		f.Nested(kTagLuaScriptRefused, l);
	}
	return f;
}

Fields EncodeLuaEncounter(const LuaEncounterRecord &r)
{
	Fields f;
	f.Bytes(kTagLuaEncounterName, r.name)
		.BytesIf(kTagLuaEncounterFilename, r.filename, "")
		.Fixed64(kTagLuaEncounterChecksum, r.checksum);
	if (!r.registrations.empty()) {
		NestedList l;
		for (const auto &e : r.registrations) {
			Fields x;
			x.Bytes(kTagLuaRegistrationTarget, e.target)
				.Varint(kTagLuaRegistrationEvent, e.event)
				.Bytes(kTagLuaRegistrationFunction, e.function)
				.Varint(kTagLuaRegistrationPosition, e.position);
			l.Add(kKindLuaRegistration, x);
		}
		f.Nested(kTagLuaEncounterRegistrations, l);
	}
	if (!r.refused.empty()) {
		NestedList l;
		for (const auto &e : r.refused) {
			Fields x;
			x.BytesIf(kTagLuaRefusalCause, e.cause, "").BytesIf(kTagLuaRefusalWhere, e.where, "");
			l.Add(kKindLuaRefusal, x);
		}
		f.Nested(kTagLuaEncounterRefused, l);
	}
	return f;
}

void AddLua(StateBuilder &b, const LuaState &s)
{
	std::vector<std::string> packages;
	for (const auto &[p, r] : s.scripts) {
		packages.push_back(p);
	}
	const auto uids = LuaScriptUids(packages);
	for (const auto &[p, r] : s.scripts) {
		b.Add(kSectionLua, uids.at(p), kKindLuaScript, EncodeLuaScript(r));
	}
	std::vector<std::string> names;
	for (const auto &[n, r] : s.encounters) {
		names.push_back(n);
	}
	const auto enc_uids = LuaEncounterUids(names);
	for (const auto &[n, r] : s.encounters) {
		b.Add(kSectionLua, enc_uids.at(n), kKindLuaEncounter, EncodeLuaEncounter(r));
	}
}

bool ReadLua(const Blob &blob, LuaState &out, std::vector<std::string> &skipped, std::string &error)
{
	out = LuaState{};
	std::map<std::string, uint64> uid_of, enc_uid_of;
	for (const auto &section : blob.sections) {
		if (section.id != kSectionLua) {
			continue;
		}
		for (const auto &rec : section.records) {
			if (rec.op == kOpUidSet) {
				continue;
			}
			if (rec.op != kOpUpsert) {
				error = "a full holds a remove in section lua";
				return false;
			}
			const std::string where = fmt::format("lua uid {:#x} kind {}", rec.uid, rec.kind);
			if (rec.kind == kKindLuaEncounter) {
				FieldView v;
				std::string e;
				LuaEncounterRecord r;
				if (!v.Parse(rec.fields, e) || !DecodeEncounter(v, r, e)) {
					error = where + ": " + e;
					return false;
				}
				if (out.encounters.count(r.name)) {
					error = where + ": encounter " + r.name + " is there twice";
					return false;
				}
				enc_uid_of[r.name] = rec.uid;
				out.encounters[r.name] = std::move(r);
				continue;
			}
			if (rec.kind != kKindLuaScript) {
				skipped.push_back(where + " (a kind this build does not know)");
				continue;
			}
			FieldView v;
			std::string e;
			LuaScriptRecord r;
			if (!v.Parse(rec.fields, e) || !DecodeScript(v, r, e)) {
				error = where + ": " + e;
				return false;
			}
			if (out.scripts.count(r.package)) {
				error = where + ": script " + r.package + " is there twice";
				return false;
			}
			uid_of[r.package] = rec.uid;
			out.scripts[r.package] = std::move(r);
		}
	}
	std::vector<std::string> packages;
	for (const auto &[p, u] : uid_of) {
		packages.push_back(p);
	}
	const auto expect = LuaScriptUids(packages);
	for (const auto &[p, u] : uid_of) {
		if (expect.at(p) != u) {
			error = fmt::format("lua script {} is at uid {:#x}, not {:#x}", p, u, expect.at(p));
			out = LuaState{};
			return false;
		}
	}
	std::vector<std::string> names;
	for (const auto &[n, u] : enc_uid_of) {
		names.push_back(n);
	}
	const auto expect_enc = LuaEncounterUids(names);
	for (const auto &[n, u] : enc_uid_of) {
		if (expect_enc.at(n) != u) {
			error = fmt::format("lua encounter {} is at uid {:#x}, not {:#x}", n, u, expect_enc.at(n));
			out = LuaState{};
			return false;
		}
	}
	return true;
}

LuaLoadAction DecideLuaLoad(uint64 checksum_here, const LuaScriptRecord &r)
{
	if (checksum_here != r.checksum) {
		return LuaLoadAction::kResetChanged;
	}
	return r.refused.empty() ? LuaLoadAction::kApply : LuaLoadAction::kResetRefused;
}

LuaLoadAction DecideEncounterLoad(bool loaded_here, uint64 checksum_here, const LuaEncounterRecord &r,
	const LuaScriptRecord *script, std::string &why)
{
	if (!r.refused.empty()) {
		why = fmt::format("its registrations were not captured ({} refused, first {} at {})", r.refused.size(),
			r.refused.front().cause, r.refused.front().where);
		return LuaLoadAction::kResetRefused;
	}
	if (!r.filename.empty() && (!loaded_here || checksum_here != r.checksum)) {
		why = loaded_here ? "its script changed since the save" : "its script does not load here";
		return LuaLoadAction::kResetChanged;
	}
	if (script) {
		if (script->checksum != r.checksum) {
			why = "its script's state is of another version of the script";
			return LuaLoadAction::kResetChanged;
		}
		if (!script->refused.empty()) {
			why = fmt::format("its script's state was not captured ({} value(s) refused, first {} at {})",
				script->refused.size(), script->refused.front().cause, script->refused.front().where);
			return LuaLoadAction::kResetRefused;
		}
	}
	why.clear();
	return LuaLoadAction::kApply;
}

bool CheckLuaValues(const LuaScriptRecord &r, std::string &error, size_t *tables)
{
	ValueReader rd;
	for (const auto &e : r.entries) {
		rd.in = e.value;
		if (!rd.Value(0)) {
			error = "lua script " + r.package + " value " + e.function + (e.function.empty() ? "" : "^") + e.name + ": " +
				rd.error;
			return false;
		}
		if (!rd.in.empty()) {
			error = "lua script " + r.package + " value " + e.name + " has bytes after its end";
			return false;
		}
	}
	if (tables) {
		*tables = rd.tables;
	}
	return true;
}

std::string DescribeLuaValue(std::string_view bytes, size_t max_items)
{
	std::string out;
	ValueReader rd;
	rd.in        = bytes;
	rd.text      = &out;
	rd.max_items = max_items;
	if (!rd.Value(0) || !rd.in.empty()) {
		return {};
	}
	return out;
}

std::vector<std::string> DescribeLuaEntries(const LuaScriptRecord &r, size_t max_items)
{
	std::vector<std::string> out(r.entries.size());
	ValueReader rd;
	rd.max_items = max_items;
	for (size_t i = 0; i < r.entries.size(); ++i) {
		rd.in   = r.entries[i].value;
		rd.text = &out[i];
		if (!rd.Value(0) || !rd.in.empty()) {
			out[i].clear();
			break;
		}
	}
	return out;
}

void LuaRefusalReport::Add(const LuaScriptRecord &r)
{
	++scripts;
	if (r.refused.empty()) {
		++carried;
		entries += r.entries.size();
		return;
	}
	++refused;
	std::set<std::string> causes;
	for (const auto &x : r.refused) {
		++values_by_cause[x.cause];
		causes.insert(x.cause);
	}
	for (const auto &c : causes) {
		++scripts_by_cause[c];
	}
}

std::vector<std::string> LuaRefusalReport::Lines() const
{
	std::vector<std::string> out;
	out.push_back(fmt::format("scripts {} carried {} refused {} values carried {}", scripts, carried, refused, entries));
	std::vector<std::pair<std::string, size_t>> by(scripts_by_cause.begin(), scripts_by_cause.end());
	std::stable_sort(by.begin(), by.end(), [](const auto &a, const auto &b) { return a.second > b.second; });
	for (const auto &[cause, n] : by) {
		out.push_back(fmt::format("cause {}: {} script(s), {} value(s)", cause, n, values_by_cause.at(cause)));
	}
	return out;
}

std::vector<size_t> LoadedRegistrationOrder(const std::string &target, const std::vector<std::string> &list,
	const std::map<std::string, LuaEncounterRecord> &records, const std::set<std::string> &carried)
{
	// The carried entries with their saved positions, and the other entries (kept as they are here) in today's order.
	// Saved positions count every encounter's entries on the target, a kept one's included, so the carried entries
	// take their saved slots and the kept ones fill the slots left over in today's order (a kept entry that was first
	// at the save is first again once the carried ones before it in the list are moved past it).
	std::vector<std::pair<uint64, size_t>> placed; // (saved position, index in list)
	std::vector<size_t> others;
	std::map<std::string, size_t> seen; // a carried encounter's entries on this target so far
	for (size_t i = 0; i < list.size(); ++i) {
		bool found = false;
		uint64 position = 0;
		if (carried.count(list[i])) {
			const auto rit = records.find(list[i]);
			if (rit != records.end()) {
				// its k-th entry here is its record's k-th registration on this target (SetUpEncounter adds them in
				// order)
				size_t k = seen[list[i]]++;
				for (const auto &g : rit->second.registrations) {
					if (g.target != target) {
						continue;
					}
					if (k-- == 0) {
						position = g.position;
						found = true;
						break;
					}
				}
			}
		}
		if (found) {
			placed.emplace_back(position, i);
		} else {
			others.push_back(i);
		}
	}
	std::stable_sort(placed.begin(), placed.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
	std::vector<size_t> order;
	order.reserve(list.size());
	size_t p = 0;
	size_t o = 0;
	while (order.size() < list.size()) {
		// slot j goes to the next carried entry when its saved position is j or earlier, else to the next kept entry
		const uint64 slot = order.size();
		if (p < placed.size() && (o == others.size() || placed[p].first <= slot)) {
			order.push_back(placed[p++].second);
		} else {
			order.push_back(others[o++]);
		}
	}
	return order;
}

UncarriedScriptAction DecideUncarriedEncounterScript(bool script_loaded_here, uint64 checksum_here,
	bool encounter_live_here, const LuaScriptRecord &r)
{
	if (!script_loaded_here) {
		return UncarriedScriptAction::kNone;
	}
	if (!encounter_live_here) {
		return UncarriedScriptAction::kReset;
	}
	return DecideLuaLoad(checksum_here, r) == LuaLoadAction::kApply ? UncarriedScriptAction::kApply
		: UncarriedScriptAction::kReset;
}

} // namespace hs::zone_state
