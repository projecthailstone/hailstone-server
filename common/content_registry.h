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

// The content registry (docs/server/content-registry.md, section 7): versioned, immutable copies of items, spells
// and AAs in segment files that world writes (common/content_build.h, SegmentWriter) and every process maps
// read-only. A Version is one content version's set of mapped segments; a Pin keeps it mapped. The Registry holds
// the version a process plays by and the one it is preparing, and swaps them at a tick boundary.
//
// Since slice R2, world builds version 0 at every boot (common/content_build.h, PublishBootVersion) and every process
// reads items and spells through Now(): SharedDatabase::GetItem / IterateItems and spells[] (common/spdat.h).

#include "common/types.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace EQ {
struct ItemData;
}
struct SPDat_Spell_Struct;

namespace hs::content {

// ---- Segment files (section 7.2) -----------------------------------------------------------------------------------

constexpr uint32 kSegmentMagic      = 0x47525348; // "HSRG"
constexpr uint16 kSegmentFormat     = 1;
constexpr size_t kSegmentHeaderSize = 64;
constexpr size_t kSegmentAlign      = 64; // bodies pad their sections to this

enum SegmentKind : uint16 {
	kSegmentItemsBase   = 1,
	kSegmentItemsDelta  = 2,
	kSegmentSpellsBase  = 3,
	kSegmentSpellsDelta = 4,
	kSegmentAa          = 5,
};

// Delta index flags.
constexpr uint32 kDeltaRetired = 1u << 0;

// The highest spell id a segment may carry. The spell index is dense (one SpellSlot per id up to the top one), and
// zones do not hash bodies, so a reader refuses an id above this instead of sizing the index from it; the writer
// refuses it too. RoF2 data tops out near 45,000.
constexpr uint32 kMaxSpellId = 1000000;

struct SegmentHeader {
	uint32 magic         = kSegmentMagic;
	uint16 format        = kSegmentFormat;
	uint16 kind          = 0;
	uint64 set_id        = 0;
	uint32 version       = 0;
	uint32 base_version  = 0; // a delta: the base it lies over; otherwise equal to version
	uint32 record_size   = 0; // sizeof(EQ::ItemData) or sizeof(SPDat_Spell_Struct); 0 for AA
	uint32 record_count  = 0;
	uint32 retired_count = 0;
	uint32 max_id        = 0;
	uint64 build_hash    = 0;
	uint64 body_hash     = 0; // hs::content::Hash of the bytes after the header
	uint64 body_size     = 0;
};

// Little-endian, exactly kSegmentHeaderSize bytes.
void          EncodeHeader(const SegmentHeader& h, uint8* out);
SegmentHeader DecodeHeader(const uint8* in);

// The record size a kind must carry in this build.
uint32 RecordSize(uint16 kind);
const char* SegmentKindName(uint16 kind);

// What a reader expects of a file. A reader refuses a file whose magic, format, kind, set, record_size or build hash
// differs, or whose size is not kSegmentHeaderSize + body_size.
struct SegmentExpect {
	uint16 kind       = 0;
	uint64 set_id     = 0;
	uint64 build_hash = 0;
};
bool CheckHeader(const SegmentHeader& h, const SegmentExpect& expect, uint64 file_size, std::string& error);

constexpr uint64 AlignUp(uint64 n, uint64 to = kSegmentAlign) { return (n + to - 1) / to * to; }

// One delta index entry, 16 bytes on disk.
struct DeltaEntry {
	uint32 id       = 0;
	uint32 version  = 0; // the content version the record last changed at
	uint32 flags    = 0; // kDeltaRetired
	uint32 reserved = 0;
};

// ---- Names (section 7.1) -------------------------------------------------------------------------------------------

std::string Hex16(uint64 v);
bool        ParseHex16(std::string_view s, uint64& out);

std::string SetDirName(uint64 set_id);                             // 16 hex digits
std::string SegmentName(uint16 kind, uint32 version, uint64 build); // items.base.<v>.<b> ...
std::string ManifestName(uint32 version, uint64 build);            // v<v>.<b>.manifest
// The legacy name: one "current" for every build. Since slice D5-2b each build has its own, CurrentName(build); world
// still writes "current" as a copy of its own for one release, so a zone from before D5-2b boots.
constexpr const char* kCurrentName = "current";
// current.<build hash, 16 hex> (docs/server/hot-patch-ops.md 4.5 item 3, slice D5-2b): the version the build with
// that hash plays by. Two releases with different build hashes run side by side, each on its own.
std::string CurrentName(uint64 build);

// ---- Manifest and "current" ------------------------------------------------------------------------------------------

struct ManifestFile {
	bool        present   = false;
	std::string name;
	uint32      version   = 0; // parsed from the name
	uint64      body_hash = 0;
};

struct Manifest {
	uint64       set_id     = 0;
	uint32       version    = 0;
	uint64       build_hash = 0;
	ManifestFile items_base;
	ManifestFile items_delta;  // may be absent: no item changes since the base
	ManifestFile spells_base;
	ManifestFile spells_delta; // may be absent
	ManifestFile aa;
};

// One key=value per line; unknown keys are ignored; a malformed line, a missing required key, or a file name that is
// not the kind's name for this build hash is refused.
bool        ParseManifest(std::string_view text, Manifest& out, std::string& error);
std::string FormatManifest(const Manifest& m);

struct CurrentLine {
	uint64 set_id     = 0;
	uint32 version    = 0;
	uint64 build_hash = 0;
};
bool        ParseCurrent(std::string_view text, CurrentLine& out, std::string& error);
std::string FormatCurrent(const CurrentLine& c);

// Which segments a process plays by (slice D5-2b). `own`: the build hash the process computes for itself (its layout
// and its item rules); `reads`: whether its layout reads segments of a build hash (LayoutReads, content_build.h: any
// item rules, this layout). Found in this order: current.<own>; else the newest current.<h> whose h it reads (world
// built them under item rules this process does not have, for example a rule changed since world's boot); else the
// legacy "current" when it names a build it reads (a world from before D5-2b). False with the reason when none
// does; a file naming a build of another layout is never taken.
bool FindCurrent(
	const std::string& root, uint64 own, const std::function<bool(uint64)>& reads, CurrentLine& out, std::string& why);
// Every current.<h> under root, parsed (unreadable ones left out), and the legacy "current" when present.
std::vector<CurrentLine> AllCurrent(const std::string& root);

// ---- AAs -------------------------------------------------------------------------------------------------------------

// The four AA tables' rows (common/repositories/base/base_aa_*_repository.h), disabled abilities included.
struct AaData {
	struct Ability {
		uint32      id                 = 0;
		int32       category           = 0;
		int32       classes            = 0;
		int32       races              = 0;
		int32       drakkin_heritage   = 0;
		int32       deities            = 0;
		int32       status             = 0;
		int32       type               = 0;
		int32       charges            = 0;
		int32       first_rank_id      = 0;
		uint8       grant_only         = 0;
		uint8       enabled            = 0;
		uint8       reset_on_death     = 0;
		uint8       auto_grant_enabled = 0;
		std::string name;
	};
	struct Rank {
		uint32 id               = 0;
		int32  upper_hotkey_sid = 0;
		int32  lower_hotkey_sid = 0;
		int32  title_sid        = 0;
		int32  desc_sid         = 0;
		int32  cost             = 0;
		int32  level_req        = 0;
		int32  spell            = 0;
		int32  spell_type       = 0;
		int32  recast_time      = 0;
		int32  expansion        = 0;
		int32  prev_id          = 0;
		int32  next_id          = 0;
	};
	struct Effect {
		uint32 rank_id   = 0;
		uint32 slot      = 0;
		int32  effect_id = 0;
		int32  base1     = 0;
		int32  base2     = 0;
	};
	struct Prereq {
		uint32 rank_id = 0;
		int32  aa_id   = 0;
		int32  points  = 0;
	};

	std::vector<Ability> abilities;
	std::vector<Rank>    ranks;
	std::vector<Effect>  effects;
	std::vector<Prereq>  prereqs;
};

std::string SerializeAa(const AaData& aa);
bool        ParseAa(const uint8* body, uint64 size, AaData& out, std::string& error);

// ---- Mapped files and versions (section 7.3) -------------------------------------------------------------------------

// One segment file mapped read-only (PROT_READ, MAP_SHARED). Unmaps on destruction. Deleting the file while it is
// mapped is harmless on Linux.
class Mapping {
public:
	static std::shared_ptr<Mapping> Open(const std::string& path, std::string& error);
	~Mapping();
	Mapping(const Mapping&)            = delete;
	Mapping& operator=(const Mapping&) = delete;

	const uint8*  Data() const { return m_data; }
	uint64        Size() const { return m_size; }
	const std::string& Path() const { return m_path; }

	const SegmentHeader& Header() const { return m_header; }
	const uint8*         Body() const { return m_data + kSegmentHeaderSize; }

	// Mappings alive in this process (tests).
	static int Live();

private:
	Mapping() = default;

	std::string   m_path;
	const uint8*  m_data = nullptr;
	uint64        m_size = 0;
	SegmentHeader m_header;
	bool          m_mapped = false; // false: m_data is a heap copy (no mmap on this platform)
};

struct SpellSlot {
	const SPDat_Spell_Struct* rec     = nullptr;
	uint32                    since   = 0;
	bool                      retired = false;
};

struct ItemSlot {
	const EQ::ItemData* rec     = nullptr;
	uint32              since   = 0;
	bool                retired = false;
};

class Version;
using Pin = std::shared_ptr<const Version>;

class Version { // immutable once built
public:
	Version() = default; // empty: no items, no spells, no AAs

	// Maps the files a manifest names from dir, checks every header against the manifest (kind, set, record size,
	// build hash, body hash, versions) and builds the lookups. Bodies are not hashed (section 7.2).
	static Pin Load(const std::string& dir, const Manifest& manifest, std::string& error);

	uint64 SetId() const { return m_set; }
	uint32 Number() const { return m_version; }
	uint32 BaseNumber() const { return m_base_version; } // the items base's version
	uint32 SpellBaseNumber() const { return m_spell_base_version; }
	uint64 BuildHash() const { return m_build; }
	// Records in the items base and the spells base, and in their deltas (slice R3c: when to write a new base).
	uint32 ItemBaseCount() const { return m_base_elements; }
	uint32 ItemDeltaCount() const { return m_item_delta_count; }
	uint32 SpellBaseCount() const { return m_spell_base_count; }
	uint32 SpellDeltaCount() const { return m_spell_delta_count; }

	const EQ::ItemData* Item(uint32 id) const; // delta first, then the base; retired items are returned
	bool                ItemRetired(uint32 id) const;
	uint32              ItemSince(uint32 id) const;
	uint32              ItemMaxId() const { return m_item_max_id; }
	const EQ::ItemData* NextItem(uint32* id) const; // IterateItems order: ascending id over base and delta

	const SPDat_Spell_Struct& Spell(int32 id) const; // a zeroed record for an id it lacks
	bool                      SpellRetired(int32 id) const;
	uint32                    SpellSince(int32 id) const;
	int32                     SpellCount() const { return static_cast<int32>(m_spell_index.size()); } // max id + 1

	const AaData& Aa() const { return m_aa; }

	// Ids changed or retired after version v. *all = true when v lies before this version's base (the zone must
	// treat everything as changed).
	std::vector<uint32> ItemsChangedSince(uint32 v, bool* all) const;
	std::vector<uint32> SpellsChangedSince(uint32 v, bool* all) const;

private:
	static Pin LoadUnguarded(const std::string& dir, const Manifest& manifest, std::string& error);
	bool BaseItemRetired(uint32 id) const;
	const EQ::ItemData* BaseItem(uint32 id) const;

	uint64 m_set                = 0;
	uint32 m_version            = 0;
	uint32 m_base_version       = 0;
	uint32 m_spell_base_version = 0;
	uint32 m_spell_base_count   = 0;
	uint64 m_build              = 0;

	std::shared_ptr<Mapping> m_items_base, m_items_delta, m_spells_base, m_spells_delta, m_aa_file;

	// items base image (FixedMemoryHashSet layout)
	uint32              m_base_offset_count = 0;
	uint32              m_base_elements     = 0;
	const uint32*       m_base_offsets      = nullptr;
	const EQ::ItemData* m_base_records      = nullptr;
	const uint32*       m_base_retired      = nullptr;
	uint32              m_base_retired_count = 0;
	uint32              m_item_max_id        = 0;

	const DeltaEntry*                      m_item_delta_index = nullptr;
	uint32                                 m_item_delta_count = 0;
	std::unordered_map<uint32, ItemSlot>   m_item_overlay; // from the delta index

	const DeltaEntry*      m_spell_delta_index = nullptr;
	uint32                 m_spell_delta_count = 0;
	std::vector<SpellSlot> m_spell_index; // dense, SpellCount() entries

	AaData m_aa;
};

// How long a version stays mapped after it stops being current (unless a pin holds it longer). Released by a later
// SwapPrepared or ReleaseRetired, never by the swap that retired it, so the outgoing version always outlives the
// tick it was swapped in. Reason: Now() hands out an unpinned reference; a reader on another thread that loaded the
// old version just before the swap, or code that keeps a GetItem pointer a little past the tick, must not find the
// pages unmapped.
constexpr std::chrono::seconds kDefaultRetireKeep{60};

// One per process (Instance); tests make their own.
//
// Per thread since step 5 (zone-hosts.md 4.8, slice H5-2): every thread keeps its own current and prepared version,
// so the zone threads of a host each swap at their own tick boundary. Prepare, SwapPrepared, DropPrepared,
// HasPrepared, Prepared and Current act on the calling thread's pins. The mappings are shared: the registry caches
// each loaded version by (set, version, build) for as long as any thread or Pin still holds it, so two threads that
// prepare one version map its files once. A thread that has never swapped (a helper thread such as world's apply
// worker) reads the version the newest SwapPrepared of any thread made current.
class Registry {
public:
	// The process registry. Never destroyed (it outlives every static destructor that might still read Now()).
	static Registry& Instance();

	// root: the folder holding "current" and the set folders. Empty: <SharedMemoryPath>/content.
	// sets_now: this registry's swaps set Now() (the calling thread's, and the process fallback).
	explicit Registry(std::string root = {}, bool sets_now = false);
	~Registry(); // a registry that sets Now() clears it first
	Registry(const Registry&)            = delete;
	Registry& operator=(const Registry&) = delete;

	void        SetRoot(std::string root);
	std::string Root() const;

	// The build this process is (slice D5-2b): `own` its BuildHash, `reads` whether its layout reads a build hash
	// (LayoutReads). Once set, OpenCurrent looks for this build's "current" (FindCurrent), and Prepare refuses a
	// version whose build hash the layout cannot read ("segments of build X, this process is build Y"). Unset (tests,
	// tools): the legacy "current" and any build, as before D5-2b.
	void   SetBuild(uint64 own, std::function<bool(uint64)> reads);
	uint64 OwnBuild() const;
	bool   Reads(uint64 build) const; // true when no build is set
	// The build hash to prepare for a version named with `named` (by world, whose build may differ): `named` when this
	// process reads it, else its own (the same content version, its own build's segments: a version world named that
	// `world content:build-segments` of this release built). Unset: `named`.
	uint64 BuildFor(uint64 named) const;

	// Boot: wait up to `wait` for "current", then Prepare and swap to the version it names. A failed Prepare (a file
	// gone, or a segment that does not match the manifest because world is publishing that version again) reads
	// "current" again and retries until `wait` runs out (section 7.1). The error is the last attempt's.
	bool OpenCurrent(std::chrono::seconds wait, std::string& error);
	// Map a new version beside the calling thread's current one (or take it from the cache when another thread
	// already has it mapped and its manifest is unchanged on disk).
	bool Prepare(uint64 set, uint32 version, uint64 build, std::string& error);
	// The tick boundary: the calling thread's prepared version becomes its current. False when nothing is prepared.
	// The outgoing version is kept mapped (see kDefaultRetireKeep); older retired versions past their keep are
	// released here.
	bool SwapPrepared();
	// Releases retired versions held longer than the keep. The owning loop may call it every tick.
	void ReleaseRetired();
	void SetRetireKeep(std::chrono::milliseconds keep);
	size_t RetiredCount() const;
	void DropPrepared();
	bool HasPrepared() const;

	// The calling thread's current version; for a thread that has none, the newest one any thread swapped to.
	Pin Current() const;
	Pin Prepared() const;

	// Drops the calling thread's pins (its current goes to the retired list, its prepared is dropped). The process
	// registry does this by itself when a thread that swapped ends; a test registry's threads call it.
	void ForgetThread();
	// Threads that hold pins, and versions in the cache that something still holds (tests).
	size_t ThreadCount() const;
	size_t CachedCount() const;

private:
	struct ThreadPins {
		Pin current;
		Pin prepared;
	};
	struct Cached {
		std::weak_ptr<const Version> version;
		std::string                  manifest_id; // the manifest file's inode, size and mtime when it was loaded
	};
	struct Key {
		uint64 set;
		uint32 version;
		uint64 build;
		bool operator==(const Key& o) const { return set == o.set && version == o.version && build == o.build; }
	};
	struct KeyHash {
		size_t operator()(const Key& k) const
		{
			return std::hash<uint64>()(k.set) ^ (std::hash<uint64>()(k.build) << 1) ^ (std::hash<uint32>()(k.version) << 2);
		}
	};

	ThreadPins& Mine(); // under m_mutex
	const ThreadPins* MineIfAny() const; // under m_mutex

	mutable std::mutex m_mutex;
	std::mutex         m_load_mutex; // one load at a time, so two threads that prepare one version map it once
	std::string        m_root;
	bool               m_sets_now = false;
	uint64                       m_own_build = 0;
	std::function<bool(uint64)>  m_reads;
	std::unordered_map<std::thread::id, ThreadPins> m_threads;
	Pin                                             m_latest; // what the newest SwapPrepared made current
	std::unordered_map<Key, Cached, KeyHash>        m_cache;

	struct Retired {
		Pin                                   pin;
		std::chrono::steady_clock::time_point at;
	};
	std::vector<Retired>      m_retired;
	std::chrono::milliseconds m_retire_keep = kDefaultRetireKeep;
};

// The published version (set, version, build) under root: its manifest read, checked against the names, and its
// segments mapped (Version::Load). Null with a reason when there is none or it does not load.
Pin LoadPublished(const std::string& root, uint64 set, uint32 version, uint64 build, std::string& error);

// The newest version at or below at_most that has a manifest for this set and build under root (slice R3c: the
// segments an apply builds over, or a boot reuses). False when there is none.
bool FindPublished(const std::string& root, uint64 set, uint64 build, uint32 at_most, uint32& version);

// The version game code reads: the calling thread's current version in the instance registry, set by the thread's own
// loop at its tick boundary (SwapPrepared); a thread_local since step 5 (slice H5-2). A thread that has never
// swapped reads the newest version any thread swapped to; an empty version before the first swap.
//
// The reference is not pinned. It is for the thread that calls SwapPrepared (the zone loop, world's main loop).
// Another thread (world's apply worker, a helper thread) takes Registry::Instance().Current(), a Pin, and reads
// through that. A pointer taken from Now() stays valid for the tick and, after a swap, for the registry's retire
// keep (kDefaultRetireKeep); anything kept longer must hold a Pin or be refreshed at the swap (section 9).
const Version& Now();

} // namespace hs::content
