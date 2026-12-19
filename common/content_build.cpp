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
#include "common/content_build.h"

#include "common/content_feed.h"
#include "common/data_verification.h"
#include "common/database.h"
#include "common/emu_constants.h"
#include "common/repositories/aa_ability_repository.h"
#include "common/repositories/aa_rank_effects_repository.h"
#include "common/repositories/aa_rank_prereqs_repository.h"
#include "common/repositories/aa_ranks_repository.h"
#include "common/repositories/damageshieldtypes_repository.h"
#include "common/repositories/spells_new_repository.h"
#include "common/rulesys.h"
#include "common/strings.h"

#include <fmt/format.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <limits>
#include <unordered_map>
#include <fstream>

#ifndef _WIN32
#include <fcntl.h>
#include <unistd.h>
#endif

namespace hs::content {

namespace {

std::string ErrnoText() { return std::strerror(errno); }

// Writes and syncs a file. The caller renames it.
bool WriteSynced(const std::string& path, const std::string& bytes, std::string& error)
{
#ifndef _WIN32
	// A fresh inode, never a truncated one: a temp name left by a crash between link and unlink (PublishNoReplace)
	// is a second name of a published file, and truncating it would change that file under its readers.
	if (::unlink(path.c_str()) != 0 && errno != ENOENT) {
		error = "cannot remove " + path + ": " + ErrnoText();
		return false;
	}
	const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
	if (fd < 0) {
		error = "cannot create " + path + ": " + ErrnoText();
		return false;
	}
	size_t done = 0;
	while (done < bytes.size()) {
		const ssize_t n = ::write(fd, bytes.data() + done, bytes.size() - done);
		if (n < 0) {
			if (errno == EINTR) {
				continue;
			}
			error = "cannot write " + path + ": " + ErrnoText();
			::close(fd);
			return false;
		}
		done += static_cast<size_t>(n);
	}
	if (::fsync(fd) != 0) {
		error = "cannot sync " + path + ": " + ErrnoText();
		::close(fd);
		return false;
	}
	if (::close(fd) != 0) {
		error = "cannot close " + path + ": " + ErrnoText();
		return false;
	}
	return true;
#else
	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
	out.close();
	if (!out) {
		error = "cannot write " + path;
		return false;
	}
	return true;
#endif
}

void SyncDirOf(const std::string& path)
{
#ifndef _WIN32
	const std::string dir = std::filesystem::path(path).parent_path().string();
	const int         fd  = ::open(dir.empty() ? "." : dir.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (fd >= 0) {
		::fsync(fd);
		::close(fd);
	}
#else
	(void) path;
#endif
}

// Replaces `to` if it exists. Only for "current".
bool RenameInto(const std::string& from, const std::string& to, std::string& error)
{
	std::error_code ec;
	std::filesystem::rename(from, to, ec);
	if (ec) {
		error = "cannot rename " + from + " to " + to + ": " + ec.message();
		std::filesystem::remove(from, ec);
		return false;
	}
	SyncDirOf(to); // make the rename durable
	return true;
}

// Gives `from` the name `to` only if `to` does not exist (section 7.1: a published file is never written again).
// The temp file is removed either way.
bool PublishNoReplace(const std::string& from, const std::string& to, std::string& error)
{
	std::error_code ec;
#ifndef _WIN32
	if (::link(from.c_str(), to.c_str()) != 0) {
		const int e = errno;
		error       = e == EEXIST ? to + " is already published; a published file is never replaced (unpublish the "
		                            "version first)"
		                          : "cannot publish " + from + " as " + to + ": " + std::strerror(e);
		std::filesystem::remove(from, ec);
		return false;
	}
	std::filesystem::remove(from, ec);
#else
	if (std::filesystem::exists(to, ec)) {
		error = to + " is already published; a published file is never replaced (unpublish the version first)";
		std::filesystem::remove(from, ec);
		return false;
	}
	std::filesystem::rename(from, to, ec);
	if (ec) {
		error = "cannot rename " + from + " to " + to + ": " + ec.message();
		std::filesystem::remove(from, ec);
		return false;
	}
#endif
	SyncDirOf(to);
	return true;
}

bool RemoveIfPresent(const std::string& path, std::string& error)
{
	std::error_code ec;
	std::filesystem::remove(path, ec);
	if (ec) {
		error = "cannot remove " + path + ": " + ec.message();
		return false;
	}
	return true;
}

void SortRetired(std::vector<uint32>& ids)
{
	std::sort(ids.begin(), ids.end());
	ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
}

void PutU32At(std::string& s, size_t at, uint32 v)
{
	for (int i = 0; i < 4; ++i) {
		s[at + i] = static_cast<char>(static_cast<uint8>(v >> (8 * i)));
	}
}

template<class Record>
bool DeltaBody(
	std::vector<Record>& records, std::string& body, uint32& retired, uint32& max_id, const std::string& what,
	std::string& error)
{
	std::sort(records.begin(), records.end(), [](const Record& a, const Record& b) { return a.id < b.id; });
	for (size_t i = 1; i < records.size(); ++i) {
		if (records[i].id == records[i - 1].id) {
			error = what + " delta has id " + std::to_string(records[i].id) + " twice";
			return false;
		}
	}
	const uint64 n      = records.size();
	const uint64 rec_at = AlignUp(n * sizeof(DeltaEntry));
	body.assign(rec_at + n * sizeof(Record::record), '\0');
	retired = 0;
	max_id  = 0;
	for (uint64 i = 0; i < n; ++i) {
		const auto&  r     = records[i];
		const uint32 flags = r.retired ? kDeltaRetired : 0;
		PutU32At(body, i * 16 + 0, r.id);
		PutU32At(body, i * 16 + 4, r.version);
		PutU32At(body, i * 16 + 8, flags);
		PutU32At(body, i * 16 + 12, 0);
		std::memcpy(&body[rec_at + i * sizeof(Record::record)], &r.record, sizeof(Record::record));
		retired += r.retired ? 1 : 0;
		max_id = std::max(max_id, r.id);
	}
	return true;
}

} // namespace

bool WriteFileAtomic(const std::string& path, const std::string& bytes, bool replace, std::string& error)
{
	std::error_code ec;
	const auto      parent = std::filesystem::path(path).parent_path();
	if (!parent.empty()) {
		std::filesystem::create_directories(parent, ec);
	}
	const std::string tmp = path + ".tmp";
	if (!WriteSynced(tmp, bytes, error)) {
		std::filesystem::remove(tmp, ec);
		return false;
	}
	return replace ? RenameInto(tmp, path, error) : PublishNoReplace(tmp, path, error);
}

SegmentWriter::SegmentWriter(std::string root, uint64 set_id, uint64 build_hash)
	: m_root(std::move(root)), m_set(set_id), m_build(build_hash)
{
	m_dir = m_root + "/" + SetDirName(m_set);
}

bool SegmentWriter::Publish(const SegmentHeader& in, const std::string& body, WrittenSegment& out, std::string& error)
{
	std::error_code ec;
	std::filesystem::create_directories(m_dir, ec);
	if (ec) {
		error = "cannot create " + m_dir + ": " + ec.message();
		return false;
	}

	SegmentHeader h = in;
	h.magic         = kSegmentMagic;
	h.format        = kSegmentFormat;
	h.set_id        = m_set;
	h.build_hash    = m_build;
	h.record_size   = RecordSize(h.kind);
	h.body_size     = body.size();
	h.body_hash     = Hash(body);

	std::string bytes(kSegmentHeaderSize, '\0');
	EncodeHeader(h, reinterpret_cast<uint8*>(bytes.data()));
	bytes += body;

	const std::string name  = SegmentName(h.kind, h.version, m_build);
	const std::string final = m_dir + "/" + name;
	const std::string tmp   = final + ".tmp";
	if (!WriteSynced(tmp, bytes, error)) {
		std::filesystem::remove(tmp, ec);
		return false;
	}
	bytes.clear();
	bytes.shrink_to_fit();

	if (after_write) {
		after_write(tmp);
	}

	// Read back what is on disk and check it before anyone can map it (section 7.2: world verifies, zones trust).
	{
		std::string why;
		auto        map = Mapping::Open(tmp, why);
		bool        ok  = map != nullptr;
		if (ok) {
			SegmentExpect expect;
			expect.kind       = h.kind;
			expect.set_id     = m_set;
			expect.build_hash = m_build;
			ok = CheckHeader(map->Header(), expect, map->Size(), why);
		}
		if (ok) {
			const uint64 on_disk = Hash(std::string_view(
				reinterpret_cast<const char*>(map->Body()), static_cast<size_t>(map->Header().body_size)));
			if (on_disk != h.body_hash || map->Header().body_hash != h.body_hash) {
				why = "body hash " + Hex16(on_disk) + " on disk, " + Hex16(h.body_hash) + " written";
				ok  = false;
			}
		}
		if (!ok) {
			map.reset();
			std::filesystem::remove(tmp, ec);
			error = name + " failed its check after writing, not published: " + why;
			return false;
		}
	}

	if (!PublishNoReplace(tmp, final, error)) {
		return false;
	}
	out.name      = name;
	out.body_hash = h.body_hash;
	out.body_size = h.body_size;
	return true;
}

bool SegmentWriter::WriteItemsBase(
	uint32 version, uint32 item_count, uint32 max_id,
	const std::function<void(EQ::FixedMemoryHashSet<EQ::ItemData>&)>& fill, std::vector<uint32> retired,
	WrittenSegment& out, std::string& error)
{
	SortRetired(retired);
	const uint64 image      = EQ::FixedMemoryHashSet<EQ::ItemData>::estimated_size(item_count, max_id);
	const uint64 retired_at = AlignUp(image);
	std::string  body(retired_at + 4 * retired.size(), '\0');

	SegmentHeader h;
	h.kind         = kSegmentItemsBase;
	h.version      = version;
	h.base_version = version;
	h.max_id       = max_id;
	try {
		EQ::FixedMemoryHashSet<EQ::ItemData> hash(
			reinterpret_cast<uint8*>(body.data()), static_cast<size_t>(image), item_count, max_id);
		if (fill) {
			fill(hash);
		}
		h.record_count = static_cast<uint32>(hash.size());
	}
	catch (std::exception& ex) {
		error = std::string("items base: ") + ex.what();
		return false;
	}
	for (size_t i = 0; i < retired.size(); ++i) {
		PutU32At(body, retired_at + 4 * i, retired[i]);
	}
	h.retired_count = static_cast<uint32>(retired.size());
	return Publish(h, body, out, error);
}

bool SegmentWriter::WriteSpellsBase(
	uint32 version, const SPDat_Spell_Struct* records, uint32 count, std::vector<uint32> retired,
	WrittenSegment& out, std::string& error)
{
	if (count > kMaxSpellId + 1) {
		error = "spells base: " + std::to_string(count) + " spells, more than the limit of " +
			std::to_string(kMaxSpellId + 1);
		return false;
	}
	SortRetired(retired);
	const uint64 table      = 4 + static_cast<uint64>(count) * sizeof(SPDat_Spell_Struct);
	const uint64 retired_at = AlignUp(table);
	std::string  body(retired_at + 4 * retired.size(), '\0');
	PutU32At(body, 0, count);
	if (count > 0 && records) {
		std::memcpy(&body[4], records, static_cast<size_t>(count) * sizeof(SPDat_Spell_Struct));
	}
	for (size_t i = 0; i < retired.size(); ++i) {
		PutU32At(body, retired_at + 4 * i, retired[i]);
	}

	SegmentHeader h;
	h.kind          = kSegmentSpellsBase;
	h.version       = version;
	h.base_version  = version;
	h.record_count  = count;
	h.retired_count = static_cast<uint32>(retired.size());
	h.max_id        = count > 0 ? count - 1 : 0;
	return Publish(h, body, out, error);
}

bool SegmentWriter::WriteItemsDelta(
	uint32 version, uint32 base_version, std::vector<ItemDeltaRecord> records, WrittenSegment& out,
	std::string& error)
{
	SegmentHeader h;
	h.kind         = kSegmentItemsDelta;
	h.version      = version;
	h.base_version = base_version;
	h.record_count = static_cast<uint32>(records.size());
	std::string body;
	if (!DeltaBody(records, body, h.retired_count, h.max_id, "items", error)) {
		return false;
	}
	return Publish(h, body, out, error);
}

bool SegmentWriter::WriteSpellsDelta(
	uint32 version, uint32 base_version, std::vector<SpellDeltaRecord> records, WrittenSegment& out,
	std::string& error)
{
	SegmentHeader h;
	h.kind         = kSegmentSpellsDelta;
	h.version      = version;
	h.base_version = base_version;
	h.record_count = static_cast<uint32>(records.size());
	std::string body;
	if (!DeltaBody(records, body, h.retired_count, h.max_id, "spells", error)) {
		return false;
	}
	if (h.max_id > kMaxSpellId) {
		error = "spells delta: spell id " + std::to_string(h.max_id) + " is above the limit of " +
			std::to_string(kMaxSpellId);
		return false;
	}
	return Publish(h, body, out, error);
}

bool SegmentWriter::WriteAa(uint32 version, const AaData& aa, WrittenSegment& out, std::string& error)
{
	SegmentHeader h;
	h.kind         = kSegmentAa;
	h.version      = version;
	h.base_version = version;
	h.record_count = static_cast<uint32>(aa.abilities.size());
	for (const auto& a : aa.abilities) {
		h.max_id = std::max(h.max_id, a.id);
	}
	return Publish(h, SerializeAa(aa), out, error);
}

bool SegmentWriter::WriteManifest(const Manifest& m, std::string& error)
{
	if (m.set_id != m_set || m.build_hash != m_build) {
		error = "manifest names another set or build than this writer";
		return false;
	}
	return WriteFileAtomic(
		m_dir + "/" + ManifestName(m.version, m.build_hash), FormatManifest(m), /*replace*/ false, error);
}

bool SegmentWriter::WriteCurrent(const std::string& root, const CurrentLine& c, std::string& error, bool legacy)
{
	if (!WriteFileAtomic(root + "/" + CurrentName(c.build_hash), FormatCurrent(c), /*replace*/ true, error)) {
		return false;
	}
	return !legacy || WriteFileAtomic(root + "/" + kCurrentName, FormatCurrent(c), /*replace*/ true, error);
}

bool SegmentWriter::RemoveCurrent(const std::string& root, uint64 build, std::string& error)
{
	const std::string own = root + "/" + CurrentName(build);
	if (!RemoveIfPresent(own, error)) {
		return false;
	}
	const std::string legacy = root + "/" + kCurrentName;
	std::error_code   ec;
	if (std::filesystem::exists(legacy, ec)) {
		std::ifstream in(legacy, std::ios::binary);
		std::string   text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		in.close(); // Windows cannot remove a file while this stream holds it open.
		CurrentLine   c;
		std::string   ignored;
		if (!ParseCurrent(text, c, ignored) || c.build_hash == build) {
			if (!RemoveIfPresent(legacy, error)) {
				return false;
			}
		}
	}
	SyncDirOf(own);
	return true;
}

bool SegmentWriter::RemoveCurrent(const std::string& root, std::string& error)
{
	const std::string path = root + "/" + kCurrentName;
	if (!RemoveIfPresent(path, error)) {
		return false;
	}
	SyncDirOf(path);
	return true;
}

bool SegmentWriter::Unpublish(uint32 version, std::string& error)
{
	// The manifest first: once it is gone no reader starts on this version; a reader already past it finds a file
	// gone or a body hash that differs from the manifest's, and reads "current" again.
	if (!RemoveIfPresent(m_dir + "/" + ManifestName(version, m_build), error)) {
		return false;
	}
	for (uint16 kind : {kSegmentItemsBase, kSegmentItemsDelta, kSegmentSpellsBase, kSegmentSpellsDelta, kSegmentAa}) {
		if (!RemoveIfPresent(m_dir + "/" + SegmentName(kind, version, m_build), error)) {
			return false;
		}
	}
	SyncDirOf(m_dir + "/x");
	return true;
}

// ---- Records --------------------------------------------------------------------------------------------------------

ItemBuildRules ItemBuildRulesFromServer(Database* variables)
{
	ItemBuildRules r;
	r.disable_attuneable          = RuleB(Items, DisableAttuneable);
	r.disable_bard_focus_effects  = RuleB(Items, DisableBardFocusEffects);
	r.disable_lore                = RuleB(Items, DisableLore);
	r.disable_no_drop             = RuleB(Items, DisableNoDrop);
	r.disable_no_pet              = RuleB(Items, DisableNoPet);
	r.disable_no_rent             = RuleB(Items, DisableNoRent);
	r.disable_no_transfer         = RuleB(Items, DisableNoTransfer);
	r.disable_potion_belt         = RuleB(Items, DisablePotionBelt);
	r.disable_spell_focus_effects = RuleB(Items, DisableSpellFocusEffects);

	// Old Variable Code
	if (variables) {
		const auto flag = [&](const char* name, bool& to) {
			std::string value;
			if (variables->GetVariable(name, value) && value == "1") {
				to = true;
			}
		};
		flag("disablelore", r.disable_lore);
		flag("disablenodrop", r.disable_no_drop);
		flag("disablenorent", r.disable_no_rent);
		flag("disablenotransfer", r.disable_no_transfer);
	}
	return r;
}

#ifndef _WIN32
// The generated header must describe this compiler's layout. A size differs: a content struct changed and
// common/content_layout_hash.h was not regenerated (utils/scripts/struct_abi.py content-layout --write
// common/content_layout_hash.h). A field moved at an equal size is caught by CI, which regenerates the file. MSVC is
// left out: the hash is g++'s layout, which every server runs.
static_assert(sizeof(EQ::ItemData) == HS_CONTENT_LAYOUT_ITEM_SIZE, "common/content_layout_hash.h is stale: regenerate it");
static_assert(sizeof(SPDat_Spell_Struct) == HS_CONTENT_LAYOUT_SPELL_SIZE, "common/content_layout_hash.h is stale: regenerate it");
#endif

bool ParseLayoutHash(std::string_view text, uint64& out)
{
	if (text.size() == 18 && (text.substr(0, 2) == "0x" || text.substr(0, 2) == "0X")) {
		text.remove_prefix(2);
	}
	uint64 v = 0;
	if (text.size() != 16 || !ParseHex16(text, v) || v == 0) {
		return false;
	}
	out = v;
	return true;
}

uint64 ContentLayoutHash(std::string* note)
{
	static std::string  why;
	static const uint64 layout = [] {
		const char* env = std::getenv(kLayoutEnv);
		if (!env || !*env) {
			return kContentLayoutHash;
		}
		uint64 v = 0;
		if (!ParseLayoutHash(env, v)) {
			why = fmt::format(
				"{}=[{}] is not 16 hex digits; using the built content layout {}", kLayoutEnv, env, Hex16(kContentLayoutHash)
			);
			return kContentLayoutHash;
		}
		why = fmt::format(
			"{} set: this process says content layout {} instead of its built {} (a live test of another release)",
			kLayoutEnv, Hex16(v), Hex16(kContentLayoutHash)
		);
		return v;
	}();
	if (note) {
		*note = why;
	}
	return layout;
}

uint64 BuildHash(const ItemBuildRules& rules)
{
	return BuildHash(rules, ContentLayoutHash());
}

bool LayoutReads(uint64 build)
{
	// the 512 hashes of this binary's layout, made once
	static const std::vector<uint64> mine = [] {
		std::vector<uint64> out;
		out.reserve(512);
		for (uint32 bits = 0; bits < 512; ++bits) {
			ItemBuildRules r;
			r.disable_attuneable          = bits & 1;
			r.disable_bard_focus_effects  = bits & 2;
			r.disable_lore                = bits & 4;
			r.disable_no_drop             = bits & 8;
			r.disable_no_pet              = bits & 16;
			r.disable_no_rent             = bits & 32;
			r.disable_no_transfer         = bits & 64;
			r.disable_potion_belt         = bits & 128;
			r.disable_spell_focus_effects = bits & 256;
			out.push_back(BuildHash(r));
		}
		std::sort(out.begin(), out.end());
		return out;
	}();
	return std::binary_search(mine.begin(), mine.end(), build);
}

bool LayoutReads(uint64 build, uint64 layout)
{
	if (layout == ContentLayoutHash()) {
		return LayoutReads(build);
	}
	for (uint32 bits = 0; bits < 512; ++bits) {
		ItemBuildRules r;
		r.disable_attuneable          = bits & 1;
		r.disable_bard_focus_effects  = bits & 2;
		r.disable_lore                = bits & 4;
		r.disable_no_drop             = bits & 8;
		r.disable_no_pet              = bits & 16;
		r.disable_no_rent             = bits & 32;
		r.disable_no_transfer         = bits & 64;
		r.disable_potion_belt         = bits & 128;
		r.disable_spell_focus_effects = bits & 256;
		if (BuildHash(r, layout) == build) {
			return true;
		}
	}
	return false;
}

uint64 BuildHash(const ItemBuildRules& rules, uint64 layout)
{
	std::string bytes;
	const auto u32 = [&](uint32 v) {
		for (int i = 0; i < 4; ++i) {
			bytes.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
		}
	};
	u32(static_cast<uint32>(sizeof(EQ::ItemData)));
	u32(static_cast<uint32>(sizeof(SPDat_Spell_Struct)));
	u32(kSegmentFormat);
	for (bool b : {rules.disable_attuneable, rules.disable_bard_focus_effects, rules.disable_lore, rules.disable_no_drop,
	               rules.disable_no_pet, rules.disable_no_rent, rules.disable_no_transfer, rules.disable_potion_belt,
	               rules.disable_spell_focus_effects}) {
		bytes.push_back(b ? 1 : 0);
	}
	for (int i = 0; i < 8; ++i) { // slice D5-2b
		bytes.push_back(static_cast<char>((layout >> (8 * i)) & 0xff));
	}
	return Hash(bytes);
}

bool BuildItem(
	const ItemsRepository::Items& e, const ItemBuildRules& rules, Strictness strictness, EQ::ItemData& item,
	std::vector<Problem>& problems)
{
	(void) strictness; // legacy only until slice R3b
	(void) problems;

	memset(&item, 0, sizeof(EQ::ItemData));

	// Unique Identifier
	item.ID = e.id;

	// Minimum Status
	item.MinStatus = static_cast<uint8>(e.minstatus);

	// Name, Lore, and Comment
	strn0cpy(item.Name, e.Name.c_str(), sizeof(item.Name));
	strn0cpy(item.Lore, e.lore.c_str(), sizeof(item.Lore));
	strn0cpy(item.Comment, e.comment.c_str(), sizeof(item.Comment));

	// Flags
	item.ArtifactFlag    = e.artifactflag;
	item.Attuneable      = !rules.disable_attuneable && e.attuneable;
	item.BenefitFlag     = e.benefitflag;
	item.FVNoDrop        = e.fvnodrop;
	item.Placeable       = static_cast<uint8>(e.placeable != 0);
	item.Magic           = e.magic;
	item.NoDrop          = rules.disable_no_drop ? std::numeric_limits<uint8>::max() : e.nodrop;
	item.NoPet           = !rules.disable_no_pet && e.nopet;
	item.NoRent          = rules.disable_no_rent ? std::numeric_limits<uint8>::max() : e.norent;
	item.NoTransfer      = !rules.disable_no_transfer && e.notransfer;
	item.PendingLoreFlag = e.pendingloreflag;
	item.QuestItemFlag   = e.questitemflag;
	item.Stackable       = e.stackable;
	item.Tradeskills     = e.tradeskills;
	item.SummonedFlag    = e.summonedflag;

	// Lore
	item.LoreGroup = rules.disable_lore ? 0 : e.loregroup;
	item.LoreFlag  = !rules.disable_lore && item.LoreGroup != 0;

	// Type
	item.AugType  = e.augtype;
	item.ItemType = static_cast<uint8>(e.itemtype);
	item.SubType  = e.subtype;

	// Miscellaneous
	item.ExpendableArrow = e.expendablearrow;
	item.Light           = EQ::Clamp(e.light, -128, 127);
	item.MaxCharges      = e.maxcharges;
	item.Size            = static_cast<uint8>(e.size);
	item.StackSize       = e.stacksize;
	item.Weight          = e.weight;

	// Potion Belt
	item.PotionBelt      = !rules.disable_potion_belt && e.potionbelt;
	item.PotionBeltSlots = rules.disable_potion_belt ? 0 : static_cast<uint8>(e.potionbeltslots);

	// Merchant
	item.Favor      = e.favor;
	item.GuildFavor = e.guildfavor;
	item.Price      = e.price;
	item.SellRate   = e.sellrate;

	// Display
	item.Color           = e.color;
	item.EliteMaterial   = e.elitematerial;
	item.HerosForgeModel = e.herosforgemodel;
	item.Icon            = e.icon;
	strn0cpy(item.IDFile, e.idfile.c_str(), sizeof(item.IDFile));
	item.Material = e.material;

	// Resists
	item.CR           = EQ::Clamp(e.cr, -128, 127);
	item.DR           = EQ::Clamp(e.dr, -128, 127);
	item.FR           = EQ::Clamp(e.fr, -128, 127);
	item.MR           = EQ::Clamp(e.mr, -128, 127);
	item.PR           = EQ::Clamp(e.pr, -128, 127);
	item.SVCorruption = EQ::Clamp(e.svcorruption, -128, 127);

	// Heroic Resists
	item.HeroicCR       = e.heroic_cr;
	item.HeroicDR       = e.heroic_dr;
	item.HeroicFR       = e.heroic_fr;
	item.HeroicMR       = e.heroic_mr;
	item.HeroicPR       = e.heroic_pr;
	item.HeroicSVCorrup = e.heroic_svcorrup;

	// Stats
	item.AAgi = EQ::Clamp(e.aagi, -128, 127);
	item.ACha = EQ::Clamp(e.acha, -128, 127);
	item.ADex = EQ::Clamp(e.adex, -128, 127);
	item.AInt = EQ::Clamp(e.aint, -128, 127);
	item.ASta = EQ::Clamp(e.asta, -128, 127);
	item.AStr = EQ::Clamp(e.astr, -128, 127);
	item.AWis = EQ::Clamp(e.awis, -128, 127);

	// Heroic Stats
	item.HeroicAgi = e.heroic_agi;
	item.HeroicCha = e.heroic_cha;
	item.HeroicDex = e.heroic_dex;
	item.HeroicInt = e.heroic_int;
	item.HeroicSta = e.heroic_sta;
	item.HeroicStr = e.heroic_str;
	item.HeroicWis = e.heroic_wis;

	// Health, Mana, and Endurance
	item.HP             = e.hp;
	item.Regen          = e.regen;
	item.Mana           = e.mana;
	item.ManaRegen      = e.manaregen;
	item.Endur          = e.endur;
	item.EnduranceRegen = e.enduranceregen;

	// Bane Damage
	item.BaneDmgAmt     = e.banedmgamt;
	item.BaneDmgBody    = e.banedmgbody;
	item.BaneDmgRace    = e.banedmgrace;
	item.BaneDmgRaceAmt = e.banedmgraceamt;

	// Elemental Damage
	item.ElemDmgType = static_cast<uint8>(e.elemdmgtype);
	item.ElemDmgAmt  = static_cast<uint8>(e.elemdmgamt);

	// Combat
	item.BackstabDmg = e.backstabdmg;
	item.Damage      = e.damage;
	item.Delay       = static_cast<uint8>(e.delay);
	item.Range       = static_cast<uint8>(e.range_);

	// Combat Stats
	item.AC           = e.ac;
	item.Accuracy     = EQ::Clamp(e.accuracy, -128, 127);
	item.Attack       = e.attack;
	item.Avoidance    = EQ::Clamp(e.avoidance, -128, 127);
	item.Clairvoyance = e.clairvoyance;
	item.CombatEffects = Strings::IsNumber(e.combateffects) ? static_cast<int8>(EQ::Clamp(Strings::ToInt(e.combateffects), -128, 127)) : 0;
	item.DamageShield  = e.damageshield;
	item.DotShielding  = e.dotshielding;
	item.DSMitigation  = e.dsmitigation;
	item.Haste         = e.haste;
	item.HealAmt       = e.healamt;
	item.Purity        = e.purity;
	item.PowerSourceCapacity = e.powersourcecapacity > 0 ? static_cast<uint32>(e.powersourcecapacity) : 0;
	item.Shielding     = EQ::Clamp(e.shielding, -128, 127);
	item.SpellDmg      = e.spelldmg;
	item.SpellShield   = EQ::Clamp(e.spellshield, -128, 127);
	item.StrikeThrough = EQ::Clamp(e.strikethrough, -128, 127);
	item.StunResist    = EQ::Clamp(e.stunresist, -128, 127);

	// Restrictions
	item.AugRestrict = e.augrestrict;
	item.Classes     = e.classes;
	item.Deity       = e.deity;
	item.ItemClass   = static_cast<uint8>(e.itemclass);
	item.Races       = e.races;
	item.RecLevel    = static_cast<uint8>(e.reclevel);
	item.RecSkill    = static_cast<uint8>(e.recskill);
	item.ReqLevel    = static_cast<uint8>(e.reqlevel);
	item.Slots       = e.slots;

	// Skill Modifier
	item.SkillModValue = e.skillmodvalue;
	item.SkillModMax   = e.skillmodmax;
	item.SkillModType  = e.skillmodtype;

	// Extra Damage Skill
	item.ExtraDmgSkill = e.extradmgskill;
	item.ExtraDmgAmt   = e.extradmgamt;

	// Bard
	item.BardType  = e.bardtype;
	item.BardValue = e.bardvalue;

	// Faction
	item.FactionAmt1 = e.factionamt1;
	item.FactionMod1 = e.factionmod1;
	item.FactionAmt2 = e.factionamt2;
	item.FactionMod2 = e.factionmod2;
	item.FactionAmt3 = e.factionamt3;
	item.FactionMod3 = e.factionmod3;
	item.FactionAmt4 = e.factionamt4;
	item.FactionMod4 = e.factionmod4;

	// Augment Distiller
	item.AugDistiller = e.augdistiller;

	// Augment Slots
	item.AugSlotType[0]    = static_cast<uint8>(e.augslot1type);
	item.AugSlotVisible[0] = static_cast<uint8>(e.augslot1visible);
	item.AugSlotType[1]    = static_cast<uint8>(e.augslot2type);
	item.AugSlotVisible[1] = static_cast<uint8>(e.augslot2visible);
	item.AugSlotType[2]    = static_cast<uint8>(e.augslot3type);
	item.AugSlotVisible[2] = static_cast<uint8>(e.augslot3visible);
	item.AugSlotType[3]    = static_cast<uint8>(e.augslot4type);
	item.AugSlotVisible[3] = static_cast<uint8>(e.augslot4visible);
	item.AugSlotType[4]    = static_cast<uint8>(e.augslot5type);
	item.AugSlotVisible[4] = static_cast<uint8>(e.augslot5visible);
	item.AugSlotType[5]    = static_cast<uint8>(e.augslot6type);
	item.AugSlotVisible[5] = static_cast<uint8>(e.augslot6visible);

	// Augment Unknowns
	for (uint8 i = EQ::invaug::SOCKET_BEGIN; i <= EQ::invaug::SOCKET_END; i++) {
		item.AugSlotUnk2[i] = 0;
	}

	// LDoN
	item.LDoNTheme        = e.ldontheme;
	item.LDoNPrice        = e.ldonprice;
	item.LDoNSellBackRate = e.ldonsellbackrate;
	item.LDoNSold         = e.ldonsold;
	item.PointType        = e.pointtype;

	// Bag
	item.BagSize  = static_cast<uint8>(e.bagsize);
	item.BagSlots = EQ::Clamp(e.bagslots, 0, static_cast<int>(EQ::invbag::SLOT_COUNT));
	item.BagType  = static_cast<uint8>(e.bagtype);
	item.BagWR    = EQ::Clamp(e.bagwr, 0, 100);

	// Bard Effect
	item.Bard.Effect = rules.disable_bard_focus_effects ? 0 : e.bardeffect;
	item.Bard.Type   = rules.disable_bard_focus_effects ? 0 : static_cast<uint8>(e.bardtype);
	item.Bard.Level  = rules.disable_bard_focus_effects ? 0 : static_cast<uint8>(e.bardlevel);
	item.Bard.Level2 = rules.disable_bard_focus_effects ? 0 : static_cast<uint8>(e.bardlevel2);

	// Book
	item.Book     = static_cast<uint8>(e.book);
	item.BookType = e.booktype;

	// Click Effect
	item.CastTime     = e.casttime;
	item.CastTime_    = e.casttime_;
	item.Click.Effect = e.clickeffect;
	item.Click.Type   = static_cast<uint8>(e.clicktype);
	item.Click.Level  = static_cast<uint8>(e.clicklevel);
	item.Click.Level2 = static_cast<uint8>(e.clicklevel2);
	strn0cpy(item.ClickName, e.clickname.c_str(), sizeof(item.ClickName));
	item.RecastDelay = e.recastdelay;
	item.RecastType  = e.recasttype;

	// Focus Effect
	item.Focus.Effect = rules.disable_spell_focus_effects ? 0 : e.focuseffect;
	item.Focus.Type   = rules.disable_spell_focus_effects ? 0 : static_cast<uint8>(e.focustype);
	item.Focus.Level  = rules.disable_spell_focus_effects ? 0 : static_cast<uint8>(e.focuslevel);
	item.Focus.Level2 = rules.disable_spell_focus_effects ? 0 : static_cast<uint8>(e.focuslevel2);
	strn0cpy(item.FocusName, rules.disable_spell_focus_effects ? "" : e.focusname.c_str(), sizeof(item.FocusName));

	// Proc Effect
	item.Proc.Effect = e.proceffect;
	item.Proc.Type   = static_cast<uint8>(e.proctype);
	item.Proc.Level  = static_cast<uint8>(e.proclevel);
	item.Proc.Level2 = static_cast<uint8>(e.proclevel2);
	strn0cpy(item.ProcName, e.procname.c_str(), sizeof(item.ProcName));
	item.ProcRate = e.procrate;

	// Scroll Effect
	item.Scroll.Effect = e.scrolleffect;
	item.Scroll.Type   = static_cast<uint8>(e.scrolltype);
	item.Scroll.Level  = static_cast<uint8>(e.scrolllevel);
	item.Scroll.Level2 = static_cast<uint8>(e.scrolllevel2);
	strn0cpy(item.ScrollName, e.scrollname.c_str(), sizeof(item.ScrollName));

	// Worn Effect
	item.Worn.Effect = e.worneffect;
	item.Worn.Type   = static_cast<uint8>(e.worntype);
	item.Worn.Level  = static_cast<uint8>(e.wornlevel);
	item.Worn.Level2 = static_cast<uint8>(e.wornlevel2);
	strn0cpy(item.WornName, e.wornname.c_str(), sizeof(item.WornName));

	// Evolving Item
	item.EvolvingID    = e.evoid;
	item.EvolvingItem  = static_cast<uint8>(e.evoitem);
	item.EvolvingLevel = static_cast<uint8>(e.evolvinglevel);
	item.EvolvingMax   = static_cast<uint8>(e.evomax);

	// Scripting
	item.CharmFileID = Strings::IsNumber(e.charmfileid) ? Strings::ToUnsignedInt(e.charmfileid) : 0;
	strn0cpy(item.CharmFile, e.charmfile.c_str(), sizeof(item.CharmFile));
	strn0cpy(item.Filename, e.filename.c_str(), sizeof(item.Filename));
	item.ScriptFileID = e.scriptfileid;

	return true;
}

namespace {

// A spell payload's fields, as LoadSpellRow read a spells_new row: a missing column reads as "".
struct SpellFields {
	const std::vector<const char*>& f;
	const char* operator[](size_t i) const { return i < f.size() && f[i] ? f[i] : ""; }
};

} // namespace

bool BuildSpell(const std::vector<const char*>& fields, int32 id, uint8 damage_shield_type, SPDat_Spell_Struct& s)
{
	std::memset(&s, 0, sizeof(s));
	if (fields.size() <= SPELL_LOAD_FIELD_COUNT) {
		return false;
	}
	const SpellFields row{fields};

        s.id = id;
        strn0cpy(s.name, row[1], sizeof(s.name));
        strn0cpy(s.player_1, row[2], sizeof(s.player_1));
		strn0cpy(s.teleport_zone, row[3], sizeof(s.teleport_zone));
		strn0cpy(s.you_cast, row[4], sizeof(s.you_cast));
		strn0cpy(s.other_casts, row[5], sizeof(s.other_casts));
		strn0cpy(s.cast_on_you, row[6], sizeof(s.cast_on_you));
		strn0cpy(s.cast_on_other, row[7], sizeof(s.cast_on_other));
		strn0cpy(s.spell_fades, row[8], sizeof(s.spell_fades));

		s.range = Strings::ToFloat(row[9]);
		s.aoe_range = Strings::ToFloat(row[10]);
		s.push_back = Strings::ToFloat(row[11]);
		s.push_up = Strings::ToFloat(row[12]);
		s.cast_time=Strings::ToUnsignedInt(row[13]);
		s.recovery_time=Strings::ToUnsignedInt(row[14]);
		s.recast_time=Strings::ToUnsignedInt(row[15]);
		s.buff_duration_formula=Strings::ToUnsignedInt(row[16]);
		s.buff_duration=Strings::ToUnsignedInt(row[17]);
		s.aoe_duration=Strings::ToUnsignedInt(row[18]);
		s.mana=Strings::ToInt(row[19]);

		int y=0;
		for(y=0; y< EFFECT_COUNT;y++)
			s.base_value[y]=Strings::ToInt(row[20+y]); // effect_base_value

		for(y=0; y < EFFECT_COUNT; y++)
			s.limit_value[y]=Strings::ToInt(row[32+y]); // effect_limit_value

		for(y=0; y< EFFECT_COUNT;y++)
			s.max_value[y]=Strings::ToInt(row[44+y]);

		for(y=0; y< 4;y++)
			s.component[y]=Strings::ToInt(row[58+y]);

		for(y=0; y< 4;y++)
			s.component_count[y]=Strings::ToInt(row[62+y]);

		for(y=0; y< 4;y++)
			s.no_expend_reagent[y]=Strings::ToInt(row[66+y]);

		for(y=0; y< EFFECT_COUNT;y++)
			s.formula[y]=Strings::ToUnsignedInt(row[70+y]);

		s.good_effect=Strings::ToInt(row[83]);
		s.activated=Strings::ToInt(row[84]);
		s.resist_type=Strings::ToInt(row[85]);

		for(y=0; y< EFFECT_COUNT;y++)
			s.effect_id[y]=Strings::ToInt(row[86+y]);

		s.target_type = static_cast<SpellTargetType>(Strings::ToInt(row[98]));
		s.base_difficulty=Strings::ToInt(row[99]);

		int tmp_skill = Strings::ToInt(row[100]);

		if (tmp_skill < 0 || tmp_skill > EQ::skills::HIGHEST_SKILL)
			s.skill = EQ::skills::SkillBegging; /* not much better we can do. */ // can probably be changed to client-based 'SkillNone' once activated
        else
			s.skill = static_cast<EQ::skills::SkillType>(tmp_skill);

		s.zone_type=Strings::ToInt(row[101]);
		s.environment_type=Strings::ToInt(row[102]);
		s.time_of_day=Strings::ToInt(row[103]);

		for(y=0; y < Class::PLAYER_CLASS_COUNT;y++)
			s.classes[y]=Strings::ToInt(row[104+y]);

		s.casting_animation=Strings::ToInt(row[120]);
		s.spell_affect_index=Strings::ToInt(row[123]);
		s.disallow_sit=Strings::ToInt(row[124]);
		s.deity_agnostic=Strings::ToInt(row[125]);

		for (y = 0; y < 16; y++)
			s.deities[y]=Strings::ToInt(row[126+y]);

		s.new_icon=Strings::ToInt(row[144]);
		s.uninterruptable=Strings::ToBool(row[146]);
		s.resist_difficulty=Strings::ToInt(row[147]);
		s.unstackable_dot = Strings::ToBool(row[148]);
		s.recourse_link = Strings::ToUnsignedInt(row[150]);
		s.no_partial_resist = Strings::ToBool(row[151]);

		s.short_buff_box = Strings::ToInt(row[154]);
		s.description_id = Strings::ToInt(row[155]);
		s.type_description_id = Strings::ToInt(row[156]);
		s.effect_description_id = Strings::ToInt(row[157]);

		s.npc_no_los = Strings::ToBool(row[159]);
		s.feedbackable = Strings::ToBool(row[160]);
		s.reflectable = Strings::ToBool(row[161]);
		s.bonus_hate=Strings::ToInt(row[162]);

		s.ldon_trap = Strings::ToBool(row[165]);
		s.endurance_cost= Strings::ToInt(row[166]);
		s.timer_id= Strings::ToInt(row[167]);
		s.is_discipline = Strings::ToBool(row[168]);
		s.hate_added= Strings::ToInt(row[173]);
		s.endurance_upkeep=Strings::ToInt(row[174]);
		s.hit_number_type = Strings::ToInt(row[175]);
		s.hit_number = Strings::ToInt(row[176]);
		s.pvp_resist_base= Strings::ToInt(row[177]);
		s.pvp_resist_per_level= Strings::ToInt(row[178]);
		s.pvp_resist_cap= Strings::ToInt(row[179]);
		s.spell_category= Strings::ToInt(row[180]);
		s.pvp_duration = Strings::ToInt(row[181]);
		s.pvp_duration_cap = Strings::ToInt(row[182]);
		s.pcnpc_only_flag= Strings::ToInt(row[183]);
		s.cast_not_standing = Strings::ToInt(row[184]) != 0;
		s.can_mgb= Strings::ToBool(row[185]);
		s.dispel_flag = Strings::ToInt(row[186]);
		s.min_resist = Strings::ToInt(row[189]);
		s.max_resist = Strings::ToInt(row[190]);
		s.viral_targets = Strings::ToInt(row[191]);
		s.viral_timer = Strings::ToInt(row[192]);
		s.nimbus_effect = Strings::ToInt(row[193]);
		s.directional_start = Strings::ToFloat(row[194]);
		s.directional_end = Strings::ToFloat(row[195]);
		s.sneak = Strings::ToBool(row[196]);
		s.not_focusable = Strings::ToBool(row[197]);
		s.no_detrimental_spell_aggro = Strings::ToBool(row[198]);
		s.suspendable = Strings::ToBool(row[200]);
		s.viral_range = Strings::ToInt(row[201]);
		s.song_cap = Strings::ToInt(row[202]);
		s.no_block = Strings::ToInt(row[205]);
		s.spell_group=Strings::ToInt(row[207]);
		s.rank = Strings::ToInt(row[208]);
		s.no_resist=Strings::ToInt(row[209]);
		s.cast_restriction = Strings::ToInt(row[211]);
		s.allow_rest = Strings::ToBool(row[212]);
		s.can_cast_in_combat = Strings::ToBool(row[213]);
		s.can_cast_out_of_combat = Strings::ToBool(row[214]);
		s.override_crit_chance = Strings::ToInt(row[217]);
		s.aoe_max_targets = Strings::ToInt(row[218]);
		s.no_heal_damage_item_mod = Strings::ToInt(row[219]);
		s.caster_requirement_id = Strings::ToInt(row[220]);
		s.spell_class = Strings::ToInt(row[221]);
		s.spell_subclass = Strings::ToInt(row[222]);
		s.persist_death = Strings::ToBool(row[224]);
		s.min_distance = Strings::ToFloat(row[227]);
		s.min_distance_mod = Strings::ToFloat(row[228]);
		s.max_distance = Strings::ToFloat(row[229]);
		s.max_distance_mod = Strings::ToFloat(row[230]);
		s.min_range = Strings::ToFloat(row[231]);
		s.no_remove = Strings::ToBool(row[232]);
		s.damage_shield_type = damage_shield_type;

	return true;
}

bool SplitSpellLine(std::string& line, std::vector<const char*>& fields)
{
	fields.clear();
	fields.push_back(line.c_str());
	for (size_t i = 0; i < line.size(); ++i) {
		if (line[i] == '^') {
			line[i] = '\0';
			fields.push_back(line.c_str() + i + 1);
		}
	}
	return fields.size() == static_cast<size_t>(kSpellLineFields);
}

bool ReadSucceeded(Database& db, const std::string& table, size_t rows, std::string& error)
{
	if (rows > 0) {
		return true;
	}
	auto r = db.QueryDatabase(fmt::format("SELECT COUNT(*) FROM `{}`", table));
	if (!r.Success() || r.RowCount() != 1) {
		error = table + " could not be read: " + (r.Success() ? std::string("no count") : r.ErrorMessage());
		return false;
	}
	auto row = r.begin();
	if (row[0] && Strings::ToBigInt(row[0]) > 0) {
		error = table + " could not be read: the query returned no rows, but the table has " + row[0];
		return false;
	}
	return true;
}

// ---- World's boot build ---------------------------------------------------------------------------------------------

bool ReadBootSource(Database& db, BootSource& out, std::string& error)
{
	out = BootSource{};

	// items and damageshieldtypes, and their hashes (the check baseline), in one snapshot: what the registry builds
	// is what the baseline says it is. The baseline is not needed to build, so losing it only costs the checks. A
	// reconnect inside the snapshot (DBcore reconnects without a word) would read the rest outside it: the
	// connection id before and after tells, and drops the baseline.
	const auto connection = [&db]() -> std::string {
		auto r = db.QueryDatabase(std::string("SELECT CONNECTION_ID()"), false);
		return r.Success() && r.RowCount() == 1 && r.begin()[0] ? std::string(r.begin()[0]) : std::string();
	};
	const auto session  = connection();
	const bool snapshot = !session.empty() &&
		db.QueryDatabase(std::string("START TRANSACTION WITH CONSISTENT SNAPSHOT, READ ONLY"), false).Success();
	struct EndSnapshot {
		Database& db;
		bool      open;
		~EndSnapshot()
		{
			if (open) {
				db.QueryDatabase(std::string("COMMIT"), false);
			}
		}
	} end_snapshot{db, snapshot};
	if (!snapshot) {
		out.server_rows_error = "the items could not be read in one snapshot with their hashes";
	}
	else if (ReadServerHashes(db, out.server_rows, out.server_rows_error)) {
		out.server_rows_read = true;
	}

	// The repositories' All() cannot tell a failed query from an empty table: ReadSucceeded asks the table. An
	// empty items table builds an empty base, as shared_memory did; a failed read refuses the build.
	out.items = ItemsRepository::All(db);
	if (!ReadSucceeded(db, "items", out.items.size(), error)) {
		return false;
	}

	const auto shields = DamageshieldtypesRepository::All(db);
	if (!ReadSucceeded(db, DamageshieldtypesRepository::TableName(), shields.size(), error)) {
		return false;
	}
	for (const auto& e : shields) {
		out.damage_shields.emplace_back(e.spellid, e.type);
	}
	if (out.server_rows_read && connection() != session) {
		out.server_rows_read = false;
		out.server_rows.clear();
		out.server_rows_error = "the connection was opened again while the items were read";
	}
	if (snapshot) {
		db.QueryDatabase(std::string("COMMIT"), false);
		end_snapshot.open = false;
	}

	if (!SpellsNewRepository::ReadSpellFileLinesById(db, out.spell_lines)) {
		error = "spells_new could not be read";
		return false;
	}
	if (out.spell_lines.empty()) {
		error = "spells_new is empty";
		return false;
	}

	return ReadAaTables(db, out.aa, error);
}

AaData AaDataFromRows(
	const std::vector<AaAbilityRepository::AaAbility>&        abilities,
	const std::vector<AaRanksRepository::AaRanks>&            ranks,
	const std::vector<AaRankEffectsRepository::AaRankEffects>& effects,
	const std::vector<AaRankPrereqsRepository::AaRankPrereqs>& prereqs)
{
	AaData out;
	for (const auto& e : abilities) {
		AaData::Ability a;
		a.id                 = e.id;
		a.category           = e.category;
		a.classes            = e.classes;
		a.races              = e.races;
		a.drakkin_heritage   = e.drakkin_heritage;
		a.deities            = e.deities;
		a.status             = e.status;
		a.type               = e.type;
		a.charges            = e.charges;
		a.first_rank_id      = e.first_rank_id;
		a.grant_only         = static_cast<uint8>(e.grant_only);
		a.enabled            = e.enabled;
		a.reset_on_death     = static_cast<uint8>(e.reset_on_death);
		a.auto_grant_enabled = static_cast<uint8>(e.auto_grant_enabled);
		a.name               = e.name;
		out.abilities.push_back(std::move(a));
	}
	for (const auto& e : ranks) {
		out.ranks.push_back(
			{e.id, e.upper_hotkey_sid, e.lower_hotkey_sid, e.title_sid, e.desc_sid, e.cost, e.level_req, e.spell,
			 e.spell_type, e.recast_time, e.expansion, e.prev_id, e.next_id});
	}
	for (const auto& e : effects) {
		out.effects.push_back({e.rank_id, e.slot, e.effect_id, e.base1, e.base2});
	}
	for (const auto& e : prereqs) {
		out.prereqs.push_back({e.rank_id, e.aa_id, e.points});
	}
	return out;
}

bool ReadAaTables(Database& db, AaData& out, std::string& error)
{
	out = AaData{};
	const auto abilities = AaAbilityRepository::All(db);
	const auto ranks     = AaRanksRepository::All(db);
	const auto effects   = AaRankEffectsRepository::All(db);
	const auto prereqs   = AaRankPrereqsRepository::All(db);
	if (!ReadSucceeded(db, AaAbilityRepository::TableName(), abilities.size(), error) ||
		!ReadSucceeded(db, AaRanksRepository::TableName(), ranks.size(), error) ||
		!ReadSucceeded(db, AaRankEffectsRepository::TableName(), effects.size(), error) ||
		!ReadSucceeded(db, AaRankPrereqsRepository::TableName(), prereqs.size(), error)) {
		return false;
	}

	out = AaDataFromRows(abilities, ranks, effects, prereqs);
	return true;
}

namespace {

// Removes every manifest and segment in the set folder that belongs to another build: they can never be current
// again once this build publishes (slices 2 to 3b rebuild at every boot), and an items base is about 193 MB.
void RemoveOtherBuilds(const std::string& dir, uint64 build, std::vector<std::string>& warnings)
{
	std::error_code ec;
	if (!std::filesystem::is_directory(dir, ec)) {
		return;
	}
	const std::string mine = "." + Hex16(build);
	for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
		const std::string name = entry.path().filename().string();
		const bool ours_named  = name.find(mine) != std::string::npos;
		const bool registry    = name.rfind("items.", 0) == 0 || name.rfind("spells.", 0) == 0 ||
			name.rfind("aa.", 0) == 0 || (name.rfind("v", 0) == 0 && name.find(".manifest") != std::string::npos);
		if (!registry || ours_named) {
			continue;
		}
		std::error_code rm;
		std::filesystem::remove(entry.path(), rm);
		if (rm) {
			warnings.push_back("could not remove the old segment " + entry.path().string() + ": " + rm.message());
		}
	}
}

} // namespace

bool WithdrawBootVersion(const std::string& root, const std::function<bool(uint64)>& mine, std::string& error)
{
	namespace fs = std::filesystem;
	std::error_code ec;
	if (!fs::is_directory(root, ec)) {
		return true;
	}
	const std::string prefix = std::string(kCurrentName) + ".";
	for (const auto& entry : fs::directory_iterator(root, ec)) {
		const std::string name  = entry.path().filename().string();
		uint64            build = 0;
		if (name.size() == prefix.size() + 16 && name.compare(0, prefix.size(), prefix) == 0 &&
			ParseHex16(std::string_view(name).substr(prefix.size()), build) && mine(build) &&
			!RemoveIfPresent(entry.path().string(), error)) {
			return false;
		}
	}
	const std::string legacy = root + "/" + kCurrentName;
	if (fs::exists(legacy, ec)) {
		std::ifstream in(legacy, std::ios::binary);
		std::string   text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		in.close();
		CurrentLine c;
		std::string ignored;
		if ((!ParseCurrent(text, c, ignored) || mine(c.build_hash)) && !RemoveIfPresent(legacy, error)) {
			return false;
		}
	}
	SyncDirOf(legacy);

	const std::string dir = root + "/" + SetDirName(0);
	if (!fs::is_directory(dir, ec)) {
		return true;
	}
	for (const auto& entry : fs::directory_iterator(dir, ec)) {
		// v0.<build>.manifest
		const std::string name = entry.path().filename().string();
		uint64            build = 0;
		if (name.size() == 3 + 16 + 9 && name.compare(0, 3, "v0.") == 0 &&
			name.compare(name.size() - 9, 9, ".manifest") == 0 &&
			ParseHex16(std::string_view(name).substr(3, 16), build) && mine(build) &&
			!RemoveIfPresent(entry.path().string(), error)) {
			return false;
		}
	}
	return true;
}

bool RetireLayout(const std::string& root, uint64 layout, bool own, std::string& error)
{
	if (layout == 0) {
		error = "no content layout given";
		return false;
	}
	if (layout == ContentLayoutHash() && !own) {
		error = fmt::format(
			"content layout {} is this process's own: world withdraws its own layout's files at boot (retire it with "
			"this release's binary and `own` once none of its processes runs)", Hex16(layout)
		);
		return false;
	}
	return WithdrawBootVersion(root, [layout](uint64 build) { return LayoutReads(build, layout); }, error);
}

bool PublishBootVersion(
	const std::string& root, const ItemBuildRules& rules, const BootSource& source, BootReport& report,
	std::string& error)
{
	constexpr uint64 kBootSet     = 0;
	constexpr uint32 kBootVersion = 0;

	report       = BootReport{};
	const uint64 build = BuildHash(rules);
	report.build_hash  = build;

	// Nobody starts on the old version 0 from here on (section 7.1, "Republishing"). This path removes every other
	// build's segments in set 0 below, so the legacy "current" goes whatever build it names.
	if (!SegmentWriter::RemoveCurrent(root, build, error) || !SegmentWriter::RemoveCurrent(root, error)) {
		return false;
	}
	SegmentWriter writer(root, kBootSet, build);
	if (!writer.Unpublish(kBootVersion, error)) {
		return false;
	}
	RemoveOtherBuilds(writer.Dir(), build, report.warnings);

	// items
	uint32 max_id     = 0;
	uint32 item_count = 0;
	for (const auto& e : source.items) {
		if (e.id < 0) {
			report.warnings.push_back("item " + std::to_string(e.id) + " skipped: a negative id");
			continue;
		}
		max_id = std::max(max_id, static_cast<uint32>(e.id));
		++item_count;
	}
	std::vector<Problem> problems;
	EQ::ItemData          item;
	WrittenSegment        items_file;
	const bool items_ok = writer.WriteItemsBase(
		kBootVersion, item_count, max_id,
		[&](EQ::FixedMemoryHashSet<EQ::ItemData>& hash) {
			for (const auto& e : source.items) {
				if (e.id < 0) {
					continue;
				}
				BuildItem(e, rules, Strictness::kLegacy, item, problems);
				try {
					hash.insert(item.ID, item);
				}
				catch (std::exception& ex) {
					// as the old loop: stop at the first item the image cannot take
					report.warnings.push_back(std::string("items base: ") + ex.what());
					break;
				}
			}
			report.items = static_cast<uint32>(hash.size());
		},
		{}, items_file, error);
	if (!items_ok) {
		return false;
	}
	report.max_item_id = max_id;

	// spells
	int32 max_spell = -1;
	for (const auto& [id, line] : source.spell_lines) {
		if (id < 0 || static_cast<uint32>(id) > kMaxSpellId) {
			report.warnings.push_back(
				"spell " + std::to_string(id) + " skipped: its id is outside 0 to " + std::to_string(kMaxSpellId));
			continue;
		}
		max_spell = std::max(max_spell, id);
	}
	if (max_spell < 0) {
		error = "spells_new holds no spell with a usable id";
		return false;
	}
	report.spell_count = static_cast<uint32>(max_spell) + 1;

	std::unordered_map<int32, uint8> shield;
	for (const auto& [id, type] : source.damage_shields) {
		shield[id] = type;
	}

	std::vector<SPDat_Spell_Struct> records(report.spell_count); // value-initialized: zeroed, padding included
	std::vector<const char*>        fields;
	std::string                     line;
	for (const auto& [id, payload] : source.spell_lines) {
		if (id < 0 || id > max_spell) {
			continue;
		}
		line = payload;
		if (!SplitSpellLine(line, fields)) {
			// a text field holds '^': every later column would be shifted. Left zeroed (not a valid spell), as the
			// feed refuses the row
			report.warnings.push_back(
				"spell " + std::to_string(id) + " skipped: its line has " + std::to_string(fields.size()) +
				" fields, not " + std::to_string(kSpellLineFields) + " (a text field holds '^')");
			continue;
		}
		const auto it = shield.find(id);
		if (!BuildSpell(fields, id, it != shield.end() ? it->second : 0, records[id])) {
			report.warnings.push_back(
				"spell " + std::to_string(id) + " skipped: " + std::to_string(fields.size()) +
				" columns, the server reads " + std::to_string(SPELL_LOAD_FIELD_COUNT + 1));
			continue;
		}
		++report.spells;
	}

	WrittenSegment spells_file;
	if (!writer.WriteSpellsBase(kBootVersion, records.data(), report.spell_count, {}, spells_file, error)) {
		return false;
	}
	records.clear();
	records.shrink_to_fit();

	WrittenSegment aa_file;
	if (!writer.WriteAa(kBootVersion, source.aa, aa_file, error)) {
		return false;
	}

	Manifest m;
	m.set_id     = kBootSet;
	m.version    = kBootVersion;
	m.build_hash = build;
	const auto line_of = [](const WrittenSegment& w, ManifestFile& f) {
		f.present   = true;
		f.name      = w.name;
		f.version   = kBootVersion;
		f.body_hash = w.body_hash;
	};
	line_of(items_file, m.items_base);
	line_of(spells_file, m.spells_base);
	line_of(aa_file, m.aa);
	if (!writer.WriteManifest(m, error)) {
		return false;
	}
	return SegmentWriter::WriteCurrent(root, CurrentLine{kBootSet, kBootVersion, build}, error);
}

} // namespace hs::content
