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
#include "common/content_publish.h"

#include "common/content_build.h"
#include "common/strings.h"

#include <algorithm>
#include <filesystem>
#include <functional>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace hs::content {

namespace {

uint32 KeyId(const std::string& key)
{
	return Strings::ToUnsignedInt(key);
}

// The rows of one domain in a state.
template<class Fn>
void EachRow(const State& state, uint8 domain, Fn&& fn)
{
	for (auto it = state.rows.lower_bound(RowKey{domain, std::string()});
		 it != state.rows.end() && it->first.first == domain; ++it) {
		fn(it->first, it->second);
	}
}

const Stored* Find(const State& state, uint8 domain, uint32 id)
{
	const auto it = state.rows.find(RowKey{domain, std::to_string(id)});
	return it == state.rows.end() ? nullptr : &it->second;
}

ManifestFile Line(const WrittenSegment& w, uint32 version)
{
	ManifestFile f;
	f.present   = true;
	f.name      = w.name;
	f.version   = version;
	f.body_hash = w.body_hash;
	return f;
}

bool ReadText(const std::string& path, std::string& out)
{
	std::ifstream in(path, std::ios::binary);
	if (!in) {
		return false;
	}
	std::ostringstream ss;
	ss << in.rdbuf();
	out = ss.str();
	return true;
}

bool RegistryFileName(const std::string& name)
{
	return name.rfind("items.", 0) == 0 || name.rfind("spells.", 0) == 0 || name.rfind("aa.", 0) == 0 ||
		(name.rfind("v", 0) == 0 && name.size() > 9 && name.compare(name.size() - 9, 9, ".manifest") == 0) ||
		(name.size() > 4 && name.compare(name.size() - 4, 4, ".tmp") == 0);
}

// The items of a version: what changed (records built or retired at state's versions), over prev.
struct ItemChange {
	uint32       version = 0;
	bool         retired = false;
	EQ::ItemData record{};
};
struct SpellChange {
	uint32             version = 0;
	bool               retired = false;
	SPDat_Spell_Struct record{};
};

} // namespace

bool RegistryChangedAfter(const State& state, uint32 v)
{
	for (const uint8 d : {kDomainSpells, kDomainItems, kDomainSpellServer, kDomainAaAbility, kDomainAaRank,
			 kDomainAaRankEffect, kDomainAaRankPrereq}) {
		bool changed = false;
		EachRow(state, d, [&](const RowKey&, const Stored& row) { changed = changed || row.version > v; });
		if (changed) {
			return true;
		}
	}
	return false;
}

std::vector<uint32> RegistryItemIds(const State& state, uint32 since)
{
	std::vector<uint32> ids;
	EachRow(state, kDomainItems, [&](const RowKey& key, const Stored& row) {
		if (!row.deleted && (since == 0 || row.version > since)) {
			ids.push_back(KeyId(key.second));
		}
	});
	std::sort(ids.begin(), ids.end());
	return ids;
}

bool ReadPublishedManifest(
	const std::string& root, uint64 set, uint32 version, uint64 build, Manifest& out, std::string& error)
{
	const std::string path = root + "/" + SetDirName(set) + "/" + ManifestName(version, build);
	std::string       text;
	if (!ReadText(path, text)) {
		error = "no manifest " + path;
		return false;
	}
	if (!ParseManifest(text, out, error)) {
		error = path + ": " + error;
		return false;
	}
	return true;
}

bool WriteRegistrySegments(
	const std::string&                      root,
	const RegistrySegments&                 s,
	const State&                            state,
	const std::map<uint32, EQ::ItemData>&   items,
	const std::unordered_map<int32, uint8>& shields,
	const AaData*                           aa,
	RegistryWritten&                        out,
	std::string&                            error)
{
	out = RegistryWritten{};
	const Version* prev = s.prev.get();
	if (prev && (prev->SetId() != s.set_id || prev->BuildHash() != s.build_hash || prev->Number() >= s.version)) {
		error = "the version to build over (" + std::to_string(prev->Number()) + ") is not an older version of set " +
			Hex16(s.set_id) + " for build " + Hex16(s.build_hash);
		return false;
	}
	if (!prev && !aa) {
		error = "a full build needs the AA rows";
		return false;
	}
	const uint32 since = prev ? prev->Number() : 0;

	Manifest prev_manifest;
	if (prev && !ReadPublishedManifest(root, s.set_id, prev->Number(), s.build_hash, prev_manifest, error)) {
		return false;
	}

	SegmentWriter writer(root, s.set_id, s.build_hash);
	// what an earlier attempt at this version left (segments written, journal never committed)
	if (!writer.Unpublish(s.version, error)) {
		return false;
	}

	Manifest& m  = out.manifest;
	m.set_id     = s.set_id;
	m.version    = s.version;
	m.build_hash = s.build_hash;

	// ---- what changed after prev (everything without it) ----

	std::map<uint32, ItemChange> item_changes;
	EachRow(state, kDomainItems, [&](const RowKey& key, const Stored& row) {
		if (prev && row.version <= since) {
			return;
		}
		const uint32 id = KeyId(key.second);
		ItemChange   c;
		c.version = row.version;
		if (row.deleted) {
			const EQ::ItemData* kept = prev ? prev->Item(id) : nullptr;
			if (!kept && s.retired_items) {
				const auto h = s.retired_items->find(id);
				kept         = h != s.retired_items->end() ? &h->second : nullptr;
			}
			if (!kept) {
				++out.lost_retired;
				return;
			}
			c.retired = true;
			c.record  = *kept;
		}
		else {
			const auto it = items.find(id);
			if (it == items.end()) {
				out.warnings.push_back("item " + std::to_string(id) + " was not read: not in this version");
				return;
			}
			c.record = it->second;
		}
		item_changes.emplace(id, c);
	});
	for (const auto& [id, rec] : items) {
		(void) rec;
		if (!item_changes.count(id) && !Find(state, kDomainItems, id)) {
			out.warnings.push_back("item " + std::to_string(id) + " was read but is not in the content state");
		}
	}

	// spells: a changed spells_new row (2) or damage shield (17) rebuilds the spell's record
	std::set<uint32> spell_ids;
	for (const uint8 d : {kDomainSpells, kDomainSpellServer}) {
		EachRow(state, d, [&](const RowKey& key, const Stored& row) {
			if (!prev || row.version > since) {
				spell_ids.insert(KeyId(key.second));
			}
		});
	}
	std::map<uint32, SpellChange> spell_changes;
	std::vector<const char*>      fields;
	std::string                   line;
	for (const uint32 id : spell_ids) {
		const Stored* row    = Find(state, kDomainSpells, id);
		const Stored* shield = Find(state, kDomainSpellServer, id);
		if (!row) {
			continue; // a damage shield of a spell that does not exist
		}
		if (id > kMaxSpellId) {
			out.warnings.push_back("spell " + std::to_string(id) + " left out: above the id limit");
			continue;
		}
		SpellChange c;
		c.version = std::max(row->version, shield && (!prev || shield->version > since) ? shield->version : 0u);
		if (row->deleted) {
			const SPDat_Spell_Struct* kept = nullptr;
			if (prev && prev->Spell(static_cast<int32>(id)).id != 0) {
				kept = &prev->Spell(static_cast<int32>(id));
			}
			else if (s.retired_spells) {
				const auto h = s.retired_spells->find(id);
				kept         = h != s.retired_spells->end() ? &h->second : nullptr;
			}
			if (!kept) {
				++out.lost_retired;
				continue;
			}
			c.retired = true;
			c.record  = *kept;
		}
		else {
			line = row->payload;
			if (!SplitSpellLine(line, fields)) {
				out.warnings.push_back(
					"spell " + std::to_string(id) + " left out: its line has " + std::to_string(fields.size()) +
					" fields, not " + std::to_string(kSpellLineFields));
				continue;
			}
			const auto  it   = shields.find(static_cast<int32>(id));
			const uint8 type = it != shields.end() ? it->second : 0;
			if (!BuildSpell(fields, static_cast<int32>(id), type, c.record)) {
				out.warnings.push_back("spell " + std::to_string(id) + " left out: too few columns");
				continue;
			}
		}
		spell_changes.emplace(id, c);
	}
	out.changed_items  = item_changes.size();
	out.changed_spells = spell_changes.size();

	// ---- items ----

	const auto write_items_base = [&](const std::function<void(EQ::FixedMemoryHashSet<EQ::ItemData>&)>& fill,
									  uint32 count, uint32 max_id, std::vector<uint32> retired) -> bool {
		WrittenSegment w;
		if (!writer.WriteItemsBase(s.version, count, max_id, fill, std::move(retired), w, error)) {
			return false;
		}
		m.items_base     = Line(w, s.version);
		out.items_base   = true;
		out.items        = count;
		return true;
	};

	if (!prev) {
		uint32              max_id = 0;
		uint32              count  = 0;
		std::vector<uint32> retired; // records kept from history (slice R6): still retired in the new base
		for (const auto& [id, c] : item_changes) {
			max_id = std::max(max_id, id);
			++count;
			if (c.retired) {
				retired.push_back(id);
			}
		}
		if (!write_items_base(
				[&](EQ::FixedMemoryHashSet<EQ::ItemData>& hash) {
					for (const auto& [id, c] : item_changes) {
						hash.insert(id, c.record);
					}
				},
				count, max_id, std::move(retired))) {
			return false;
		}
	}
	else {
		// the cumulative delta: prev's delta records, then this version's changes over them
		std::map<uint32, ItemChange> delta;
		bool                         all = false;
		for (const uint32 id : prev->ItemsChangedSince(prev->BaseNumber(), &all)) {
			if (const auto* rec = prev->Item(id)) {
				ItemChange c;
				c.version = prev->ItemSince(id);
				c.retired = prev->ItemRetired(id);
				c.record  = *rec;
				delta.emplace(id, c);
			}
		}
		for (const auto& [id, c] : item_changes) {
			delta[id] = c;
		}

		const uint64 base = prev->ItemBaseCount();
		if (!item_changes.empty() && delta.size() * 100 > static_cast<uint64>(s.compact_percent) * base) {
			// a new base: prev's records with the changes over them, and no delta
			std::vector<uint32> retired;
			uint32              max_id = 0;
			uint32              count  = 0;
			{
				uint32 id = 0;
				while (prev->NextItem(&id)) {
					const uint32 at = id - 1;
					if (!item_changes.count(at)) {
						++count;
						max_id = std::max(max_id, at);
						if (prev->ItemRetired(at)) {
							retired.push_back(at);
						}
					}
				}
			}
			for (const auto& [id, c] : item_changes) {
				++count;
				max_id = std::max(max_id, id);
				if (c.retired) {
					retired.push_back(id);
				}
			}
			std::sort(retired.begin(), retired.end());
			if (!write_items_base(
					[&](EQ::FixedMemoryHashSet<EQ::ItemData>& hash) {
						uint32 id = 0;
						while (const EQ::ItemData* rec = prev->NextItem(&id)) {
							if (!item_changes.count(id - 1)) {
								hash.insert(id - 1, *rec);
							}
						}
						for (const auto& [cid, c] : item_changes) {
							hash.insert(cid, c.record);
						}
					},
					count, max_id, std::move(retired))) {
				return false;
			}
		}
		else {
			m.items_base = prev_manifest.items_base;
			out.items    = static_cast<uint32>(base);
			if (!delta.empty()) {
				std::vector<ItemDeltaRecord> records;
				records.reserve(delta.size());
				for (const auto& [id, c] : delta) {
					ItemDeltaRecord r;
					r.id      = id;
					r.version = c.version;
					r.retired = c.retired;
					r.record  = c.record;
					records.push_back(r);
				}
				WrittenSegment w;
				if (!writer.WriteItemsDelta(s.version, prev->BaseNumber(), std::move(records), w, error)) {
					return false;
				}
				m.items_delta  = Line(w, s.version);
				out.item_delta = static_cast<uint32>(delta.size());
			}
		}
	}

	// ---- spells ----

	const auto write_spells_base = [&](const std::vector<SPDat_Spell_Struct>& records, std::vector<uint32> retired) {
		WrittenSegment w;
		if (!writer.WriteSpellsBase(
				s.version, records.data(), static_cast<uint32>(records.size()), std::move(retired), w, error)) {
			return false;
		}
		m.spells_base   = Line(w, s.version);
		out.spells_base = true;
		out.spells      = static_cast<uint32>(records.size());
		return true;
	};

	if (!prev) {
		if (spell_changes.empty()) {
			error = "no spell could be built: spells_new is empty";
			return false;
		}
		std::vector<SPDat_Spell_Struct> records(spell_changes.rbegin()->first + 1); // zeroed, padding included
		std::vector<uint32>             retired;
		for (const auto& [id, c] : spell_changes) {
			records[id] = c.record;
			if (c.retired) {
				retired.push_back(id);
			}
		}
		if (!write_spells_base(records, std::move(retired))) {
			return false;
		}
	}
	else {
		std::map<uint32, SpellChange> delta;
		bool                          all = false;
		for (const uint32 id : prev->SpellsChangedSince(prev->SpellBaseNumber(), &all)) {
			SpellChange c;
			c.version = prev->SpellSince(static_cast<int32>(id));
			c.retired = prev->SpellRetired(static_cast<int32>(id));
			c.record  = prev->Spell(static_cast<int32>(id));
			delta.emplace(id, c);
		}
		for (const auto& [id, c] : spell_changes) {
			delta[id] = c;
		}

		const uint64 base = prev->SpellBaseCount();
		if (!spell_changes.empty() && delta.size() * 100 > static_cast<uint64>(s.compact_percent) * base) {
			const uint32 count = std::max<uint32>(
				static_cast<uint32>(prev->SpellCount()), spell_changes.rbegin()->first + 1);
			std::vector<SPDat_Spell_Struct> records(count);
			std::vector<uint32>             retired;
			for (uint32 id = 0; id < count; ++id) {
				const auto it = spell_changes.find(id);
				if (it != spell_changes.end()) {
					records[id] = it->second.record;
					if (it->second.retired) {
						retired.push_back(id);
					}
				}
				else if (id < static_cast<uint32>(prev->SpellCount())) {
					records[id] = prev->Spell(static_cast<int32>(id));
					if (prev->SpellRetired(static_cast<int32>(id))) {
						retired.push_back(id);
					}
				}
			}
			if (!write_spells_base(records, std::move(retired))) {
				return false;
			}
		}
		else {
			m.spells_base = prev_manifest.spells_base;
			if (!delta.empty()) {
				std::vector<SpellDeltaRecord> records;
				records.reserve(delta.size());
				for (const auto& [id, c] : delta) {
					SpellDeltaRecord r;
					r.id      = id;
					r.version = c.version;
					r.retired = c.retired;
					r.record  = c.record;
					records.push_back(r);
				}
				WrittenSegment w;
				if (!writer.WriteSpellsDelta(s.version, prev->SpellBaseNumber(), std::move(records), w, error)) {
					return false;
				}
				m.spells_delta  = Line(w, s.version);
				out.spell_delta = static_cast<uint32>(delta.size());
			}
			out.spells = std::max<uint32>(
				static_cast<uint32>(prev->SpellCount()), delta.empty() ? 0 : delta.rbegin()->first + 1);
		}
	}

	// ---- AAs: one file per version, whole ----
	{
		WrittenSegment w;
		if (!writer.WriteAa(s.version, aa ? *aa : prev->Aa(), w, error)) {
			return false;
		}
		m.aa = Line(w, s.version);
	}
	return true;
}

size_t PruneSegments(
	const std::string& root, const Manifest& keep, std::chrono::seconds keep_for, std::vector<std::string>* warnings)
{
	// the files of `keep`, and (slice D5-2b) of every version a "current" names: another build's, running beside this
	// one, is never pruned under its zones
	std::map<std::string, std::set<std::string>> kept; // set folder -> names
	const auto keep_manifest = [&](const Manifest& m) {
		auto& names = kept[SetDirName(m.set_id)];
		for (const ManifestFile* f : {&m.items_base, &m.items_delta, &m.spells_base, &m.spells_delta, &m.aa}) {
			if (f->present) {
				names.insert(f->name);
			}
		}
		names.insert(ManifestName(m.version, m.build_hash));
	};
	keep_manifest(keep);
	for (const auto& c : AllCurrent(root)) {
		Manifest    m;
		std::string ignored;
		if (ReadPublishedManifest(root, c.set_id, c.version, c.build_hash, m, ignored)) {
			keep_manifest(m);
		}
		else {
			kept[SetDirName(c.set_id)].insert(ManifestName(c.version, c.build_hash));
		}
	}
	const std::string keep_dir = SetDirName(keep.set_id);

	namespace fs = std::filesystem;
	std::error_code ec;
	if (!fs::is_directory(root, ec)) {
		return 0;
	}
	const auto now     = fs::file_time_type::clock::now();
	size_t     removed = 0;
	for (const auto& set_entry : fs::directory_iterator(root, ec)) {
		if (!set_entry.is_directory(ec)) {
			continue;
		}
		const std::string set_name = set_entry.path().filename().string();
		uint64            set_id   = 0;
		if (!ParseHex16(set_name, set_id)) {
			continue; // not a set folder
		}
		const bool current_set = set_name == keep_dir;
		const auto set_kept    = kept.find(set_name);
		size_t     left        = 0;
		for (const auto& entry : fs::directory_iterator(set_entry.path(), ec)) {
			const std::string name = entry.path().filename().string();
			if (!RegistryFileName(name) || (set_kept != kept.end() && set_kept->second.count(name))) {
				++left;
				continue;
			}
			std::error_code te;
			const auto      written = fs::last_write_time(entry.path(), te);
			if (te || now - written < keep_for) {
				++left;
				continue;
			}
			std::error_code rm;
			fs::remove(entry.path(), rm);
			if (rm) {
				++left;
				if (warnings) {
					warnings->push_back("could not remove " + entry.path().string() + ": " + rm.message());
				}
				continue;
			}
			++removed;
		}
		if (left == 0 && !current_set) {
			std::error_code rm;
			fs::remove(set_entry.path(), rm);
		}
	}
	return removed;
}

} // namespace hs::content
