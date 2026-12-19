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

// The zone state container (docs/server/zone-state.md 5): HSZS (a full snapshot) and HSZD (a delta). This file
// knows bytes only: the header, sections, records, tagged fields, varints, the CRC, zlib, the state digest (5.3) and
// the uid set records (8.1). It knows no zone code; zone/zone_state_*.cpp turn objects into records and back.
//
// Layout (all integers little-endian):
//   header   106 bytes (Header below, offsets in zone-state.md 5.1)
//   body     sections; with blob flag kBlobCompressed: u32 raw body length, then one zlib stream of the sections
//   crc      u32 CRC32 (common/crc32.h) of every byte before it
// A section:  u16 id, u8 major, u8 minor, u8 flags, varint count, u32 length, then `length` bytes of records.
// A record:   u8 op; ops 1 and 2: u64 uid, varint kind; then varint length and `length` bytes of fields. A remove (op 2)
//             has length 0. A uid set (op 3) has no uid and no kind; its fields are tag 1 (bytes): the section's live
//             uids, ascending, as varint deltas (the first from 0).
// A field:    varint key (tag << 3 | wire), then the value by wire type (schema.h Wire).
// A nested record (wire 5): varint kind, varint length, fields.
//
// The parser never reads past the end of its input: every count and length is checked against the bytes left, and a
// blob that does not end exactly at its CRC is refused.

#include "common/types.h"
#include "common/zone_state/schema.h"

#include <array>
#include <cstddef>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hs::zone_state {

constexpr uint32 kMagicFull  = 0x535A5348; // "HSZS"
constexpr uint32 kMagicDelta = 0x445A5348; // "HSZD"
constexpr uint16 kFormat     = 1;
constexpr size_t kHeaderSize = 106;
constexpr size_t kCrcSize    = 4;
// The largest body a reader inflates or accepts (a busy zone is ~1 MB raw, zone-state.md 5.5).
constexpr size_t kMaxBodyBytes = 256u * 1024u * 1024u;
// Deflate's best ratio is about 1032:1: a compressed body stating a raw length above its size times this (plus slack
// for the zlib header and a tiny stream) is refused before the reader allocates.
constexpr uint64 kMaxInflateRatio = 1032;
constexpr uint64 kInflateSlack    = 4096;
// Deepest nesting of wire-5 records a reader follows.
constexpr int kMaxNesting = 8;

enum BlobFlag : uint16 {
	kBlobCompressed = 1 << 0,
	kBlobMove       = 1 << 1, // a planned move's final copy
	kBlobCold       = 1 << 2, // written at shutdown
	kBlobResync     = 1 << 3, // a full sent because the backup asked for one
};

enum SectionFlag : uint8 {
	kSectionDroppable = 1 << 0, // a loader that cannot read it may skip it with a log line
	kSectionReplace   = 1 << 1, // deltas: the section replaces the whole list
	kSectionGone      = 1 << 2, // deltas (S5-19): the section leaves the state, records and all; no record may follow
};

enum Op : uint8 {
	kOpUpsert = 1,
	kOpRemove = 2,
	kOpUidSet = 3,
};

struct Header {
	bool                   delta = false; // magic HSZD; false: HSZS
	uint16                 format = kFormat;
	uint16                 flags = 0; // BlobFlag; kBlobCompressed is set by BlobWriter::Finish
	uint32                 zone_id = 0;
	uint32                 instance_id = 0;
	uint16                 instance_version = 0;
	uint64                 epoch = 0;
	uint64                 seq = 0;
	uint64                 base_seq = 0; // deltas: the seq they follow; full: 0
	uint64                 content_set_id = 0;
	uint32                 content_version = 0;
	uint64                 content_build_hash = 0;
	std::array<uint8, 20>  build_sha{};
	uint64                 wall_ms = 0;
	uint64                 state_digest = 0; // of the whole state at seq, in a delta too
	uint32                 record_count = 0; // live records in the whole state at seq, in a delta too
	uint16                 section_count = 0; // set by BlobWriter::Finish
};

// The writer's git sha: 40 hex digits in, 20 bytes out. False (and the sha left zero) on anything else.
bool SetBuildShaHex(Header &header, std::string_view hex);
std::string BuildShaHex(const Header &header);

// ---------------------------------------------------------------------------------------------------------------------
// Varints (LEB128, at most 10 bytes) and zigzag.

void PutVarint(std::string &out, uint64 value);
// Reads one varint from the front of `in` and advances it. False on a truncated or over-long (more than 64 bits)
// varint; `in` is then unchanged.
bool GetVarint(std::string_view &in, uint64 &value);
inline uint64 ZigZag(int64 v) { return (static_cast<uint64>(v) << 1) ^ static_cast<uint64>(v >> 63); }
inline int64 UnZigZag(uint64 v) { return static_cast<int64>(v >> 1) ^ -static_cast<int64>(v & 1); }

// 64-bit FNV-1a.
uint64 Fnv1a64(std::string_view bytes, uint64 hash = 0xcbf29ce484222325ull);

// ---------------------------------------------------------------------------------------------------------------------
// Writing one record's fields. Tags must be written in strictly ascending order (rule 5: deterministic bytes); a tag
// out of order, a repeated tag or tag 0 makes the writer !ok() and every record built from it is refused.
// The *If forms leave a field out when it equals its default (rule 4).

class NestedList;

class Fields {
public:
	Fields &Varint(uint32 tag, uint64 value);
	Fields &Sint(uint32 tag, int64 value);
	Fields &Bool(uint32 tag, bool value) { return Varint(tag, value ? 1 : 0); }
	Fields &Float(uint32 tag, float value);
	Fields &Double(uint32 tag, double value);
	Fields &Fixed64(uint32 tag, uint64 value);
	Fields &Bytes(uint32 tag, std::string_view value);
	Fields &Nested(uint32 tag, const NestedList &list);

	Fields &VarintIf(uint32 tag, uint64 value, uint64 def) { return value == def ? *this : Varint(tag, value); }
	Fields &SintIf(uint32 tag, int64 value, int64 def) { return value == def ? *this : Sint(tag, value); }
	Fields &BoolIf(uint32 tag, bool value, bool def) { return value == def ? *this : Bool(tag, value); }
	// Compared by bit pattern, so -0.0 and NaN payloads are kept.
	Fields &FloatIf(uint32 tag, float value, float def);
	Fields &DoubleIf(uint32 tag, double value, double def);
	Fields &BytesIf(uint32 tag, std::string_view value, std::string_view def)
	{
		return value == def ? *this : Bytes(tag, value);
	}

	bool ok() const { return ok_; }
	const std::string &bytes() const { return bytes_; }
	bool empty() const { return bytes_.empty(); }

private:
	bool Key(uint32 tag, Wire wire);

	std::string bytes_;
	uint32      last_tag_ = 0;
	bool        ok_ = true;
};

// A wire-5 value: records without op and uid.
class NestedList {
public:
	NestedList &Add(uint32 kind, const Fields &fields);
	size_t count() const { return count_; }
	bool ok() const { return ok_; }
	const std::string &bytes() const { return bytes_; }

private:
	std::string bytes_;
	size_t      count_ = 0;
	bool        ok_ = true;
};

// ---------------------------------------------------------------------------------------------------------------------
// Reading one record's fields.

struct Field {
	uint32           tag = 0;
	Wire             wire = kWireVarint;
	uint64           value = 0; // varint, zigzag (raw), fixed32 and fixed64 bits
	std::string_view bytes;     // wire 4: the bytes; wire 5: the list after its count
	uint64           count = 0; // wire 5: the list's record count
};

// Fields by tag. Unknown tags are kept but never asked for, so they are skipped; a missing tag gives the caller's
// default. A getter asked for a tag stored with another wire type gives the default and sets wire_error().
class FieldView {
public:
	// False on truncated or malformed fields, a repeated tag, or nesting deeper than kMaxNesting.
	bool Parse(std::string_view fields, std::string &error, int depth = 0);

	bool Has(uint32 tag) const { return fields_.count(tag) != 0; }
	uint64 U(uint32 tag, uint64 def = 0) const;
	int64 S(uint32 tag, int64 def = 0) const;
	bool B(uint32 tag, bool def = false) const { return U(tag, def ? 1 : 0) != 0; }
	float F(uint32 tag, float def = 0.0f) const;
	double D(uint32 tag, double def = 0.0) const;
	uint64 Fixed64(uint32 tag, uint64 def = 0) const;
	std::string_view Bytes(uint32 tag, std::string_view def = {}) const;

	struct NestedRecord {
		uint32           kind = 0;
		std::string_view fields;
	};
	// A missing tag gives an empty list. False (and an empty list) on a wire type mismatch.
	bool Nested(uint32 tag, std::vector<NestedRecord> &out) const;

	bool wire_error() const { return wire_error_; }
	const std::map<uint32, Field> &all() const { return fields_; }

private:
	const Field *Get(uint32 tag, Wire wire) const;

	std::map<uint32, Field> fields_;
	mutable bool            wire_error_ = false;
};

// ---------------------------------------------------------------------------------------------------------------------
// Writing a blob.

class BlobWriter {
public:
	explicit BlobWriter(const Header &header) : header_(header) {}

	// Sections must be begun in strictly ascending id order, each ended before the next. flags: SectionFlag.
	void BeginSection(uint16 id, uint8 major, uint8 minor, uint8 flags = 0);
	// Begin a section with schema.h's major, minor and droppable flag. Unknown ids make the writer fail.
	void BeginSection(uint16 id, uint8 extra_flags = 0);
	// Records in strictly ascending uid order inside a section (rule 5). A uid set may come anywhere in the section
	// and at most once.
	void Upsert(uint64 uid, uint32 kind, const Fields &fields);
	void UpsertRaw(uint64 uid, uint32 kind, std::string_view fields);
	void Remove(uint64 uid);
	void UidSet(const std::vector<uint64> &sorted_uids);
	void EndSection();

	// The blob. compress: zlib the body at `level` (1 is the default for the stream, zone-state.md 5.5). Empty, with
	// error() set, if any step failed.
	std::string Finish(bool compress = false, int level = 1);

	bool ok() const { return error_.empty(); }
	const std::string &error() const { return error_; }

private:
	void Fail(std::string message);
	bool InSection(const char *what);
	void Record(uint8 op, uint64 uid, uint32 kind, std::string_view fields);

	Header      header_;
	std::string body_;
	std::string section_records_;
	uint64      section_count_records_ = 0;
	uint16      section_id_ = 0;
	uint8       section_major_ = 0;
	uint8       section_minor_ = 0;
	uint8       section_flags_ = 0;
	bool        in_section_ = false;
	bool        section_has_uid_ = false;
	bool        section_has_uid_set_ = false;
	uint64      section_last_uid_ = 0;
	uint16      last_section_id_ = 0;
	uint16      sections_ = 0;
	std::string error_;
};

// An uncompressed blob (HSZS or HSZD) with its body zlib-compressed at `level`: same header (flag kBlobCompressed
// set), the CRC made again. A blob already compressed is returned as it is. Empty with `error` on a malformed blob.
// The continuous copies (S5-19) serialize on the zone thread and compress here, on the host thread.
std::string CompressBlob(std::string_view blob, int level, std::string &error);

// ---------------------------------------------------------------------------------------------------------------------
// Reading a blob.

struct Record {
	Op                  op = kOpUpsert;
	uint64              uid = 0;
	uint32              kind = 0;
	std::string         fields; // upsert: the fields; remove: empty; uid set: the raw fields
	std::vector<uint64> uids;   // uid set: the decoded, ascending uids
};

struct SectionData {
	uint16              id = 0;
	uint8               major = 0;
	uint8               minor = 0;
	uint8               flags = 0;
	std::vector<Record> records;

	bool droppable() const { return (flags & kSectionDroppable) != 0; }
	bool replace() const { return (flags & kSectionReplace) != 0; }
	bool gone() const { return (flags & kSectionGone) != 0; }
};

struct Blob {
	Header                   header;
	std::vector<SectionData> sections;
};

// Parses and checks a whole blob: magic, format, CRC, the compressed body, every section, record and length. Fields
// are kept as bytes (FieldView reads them). False with a reason on anything malformed; never reads past `bytes`.
bool ParseBlob(std::string_view bytes, Blob &out, std::string &error);
// The header alone (no CRC check): for routing and logs.
bool PeekHeader(std::string_view bytes, Header &out, std::string &error);

// The schema check a loader makes before it uses a blob (zone-state.md 5.4, 6.2 step 1): every section whose major
// this build cannot read (schema.h kReadableMajors) is dropped, with a line in `dropped`, if the blob marks it
// droppable, and refuses the blob otherwise.
bool CheckSections(Blob &blob, std::vector<std::string> &dropped, std::string &error);

// Recomputes and writes the CRC of a blob in place (tools and tests that edit a blob). False if it is too short.
bool ResealCrc(std::string &blob);

// ---------------------------------------------------------------------------------------------------------------------
// The state digest (zone-state.md 5.3).

// A live record's hash: FNV-1a 64 over u16 section, u64 uid (both little-endian), varint kind, then the field bytes.
uint64 RecordHash(uint16 section, uint64 uid, uint32 kind, std::string_view fields);

// The digest of a whole state, kept incrementally: the sum (mod 2^64) of every live record's hash.
class StateDigest {
public:
	void Upsert(uint16 section, uint64 uid, uint32 kind, std::string_view fields);
	void Remove(uint16 section, uint64 uid);
	void Clear();

	uint64 digest() const { return digest_; }
	uint32 count() const { return static_cast<uint32>(hashes_.size()); }
	// The digest summed again from the kept hashes (a test of the incremental sum).
	uint64 Recompute() const;

private:
	std::map<std::pair<uint16, uint64>, uint64> hashes_;
	uint64                                      digest_ = 0;
};

// ---------------------------------------------------------------------------------------------------------------------
// A state as records (the backup's map, zone-state.md 8.1): records as bytes by (section, uid), the digest kept as
// they change. It applies fulls and deltas and writes itself out as a full.

class RecordMap {
public:
	enum class Result {
		Ok,
		BaseMismatch,   // a delta whose base_seq is not this map's seq: ask for a full
		Malformed,      // a full with a remove, a record in a section of the wrong major: ask for a full
		DigestMismatch, // applied, but digest or count differ from the header's: ask for a full
	};

	// Replaces the map with a full (HSZS) blob. A delta here is Malformed.
	Result LoadFull(const Blob &blob);
	// Applies a delta (HSZD) blob: replace sections are cleared first, then upserts, removes and uid sets in order; a
	// gone section (kSectionGone, no records) is taken out of the map, so its full no longer has it.
	// After anything but Ok and BaseMismatch the map is not trustworthy until the next LoadFull (broken()).
	Result ApplyDelta(const Blob &blob);

	// The map as a full blob: header fields from `header` (zone, epoch, content, build, wall clock, flags), with seq,
	// digest, record count and the sections from the map. Sections in id order, records in uid order.
	// Returns an empty string (no blob) when the map was never loaded or is broken(): such a map holds a state no
	// writer vouched for, and a full written from it would carry a self-consistent digest (zone-state.md 5.3).
	std::string ToFull(Header header, bool compress = false, int level = 1) const;

	uint64 seq() const { return seq_; }
	uint64 digest() const { return digest_.digest(); }
	uint32 count() const { return digest_.count(); }
	bool broken() const { return broken_; }
	bool loaded() const { return loaded_; }

	struct Entry {
		uint32      kind = 0;
		std::string fields;
	};
	const Entry *Find(uint16 section, uint64 uid) const;
	size_t SectionSize(uint16 section) const;

	const StateDigest &digest_state() const { return digest_; }

private:
	struct SectionState {
		uint8                   major = 0;
		uint8                   minor = 0;
		uint8                   flags = 0; // only kSectionDroppable is kept
		std::map<uint64, Entry> records;
	};

	bool ApplySection(const SectionData &section, bool full);
	void Put(SectionState &state, uint16 id, uint64 uid, uint32 kind, const std::string &fields);
	void Erase(SectionState &state, uint16 id, uint64 uid);
	Result Check(const Header &header);

	std::map<uint16, SectionState> sections_;
	StateDigest                    digest_;
	uint64                         seq_ = 0;
	bool                           broken_ = false;
	bool                           loaded_ = false;
};

// ---------------------------------------------------------------------------------------------------------------------
// The tag lock (tests/zone_state/tags.lock): every tag ever assigned, one per line, append-only:
//   <section> <kind> <tag> <wire name> <field name>
// '#' starts a comment. A check fails when a live tag (schema.h kTags) is missing from the lock, differs from it in
// wire type or name, is a retired tag, or is listed twice; or when a lock line has no live or retired tag (a tag removed
// without being retired); or when the lock lists one (section, kind, tag) twice.

struct TagLockEntry {
	uint16      section = 0;
	uint32      kind = 0;
	uint32      tag = 0;
	Wire        wire = kWireVarint;
	std::string name;
	int         line = 0;
};

bool ParseTagLock(std::string_view text, std::vector<TagLockEntry> &out, std::string &error);
// Every problem found, one line each; empty when the lock and the tables agree.
std::vector<std::string> CheckTagLock(
	const std::vector<TagLockEntry> &lock,
	const TagDef *live, size_t live_count,
	const TagDef *retired, size_t retired_count
);

} // namespace hs::zone_state
