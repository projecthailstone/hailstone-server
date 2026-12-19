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
#include "common/zone_state/format.h"

#include "common/crc32.h"

#include <algorithm>
#include <cstring>
#include <set>
#include <tuple>
#include <zlib.h>

namespace hs::zone_state {

namespace {

void PutU8(std::string &out, uint8 v) { out.push_back(static_cast<char>(v)); }

void PutLE(std::string &out, uint64 v, int bytes)
{
	for (int i = 0; i < bytes; ++i) {
		out.push_back(static_cast<char>((v >> (8 * i)) & 0xFF));
	}
}

uint64 GetLE(const char *p, int bytes)
{
	uint64 v = 0;
	for (int i = 0; i < bytes; ++i) {
		v |= static_cast<uint64>(static_cast<uint8>(p[i])) << (8 * i);
	}
	return v;
}

// Takes `bytes` little-endian bytes from the front of `in`. False, `in` unchanged, if there are fewer.
bool TakeLE(std::string_view &in, int bytes, uint64 &v)
{
	if (in.size() < static_cast<size_t>(bytes)) {
		return false;
	}
	v = GetLE(in.data(), bytes);
	in.remove_prefix(bytes);
	return true;
}

uint32 Crc(std::string_view bytes)
{
	return CRC32::Generate(reinterpret_cast<const uint8 *>(bytes.data()), static_cast<uint32>(bytes.size()));
}

uint32 FloatBits(float f)
{
	uint32 u;
	std::memcpy(&u, &f, sizeof(u));
	return u;
}

uint64 DoubleBits(double d)
{
	uint64 u;
	std::memcpy(&u, &d, sizeof(u));
	return u;
}

void WriteHeader(std::string &out, const Header &h)
{
	PutLE(out, h.delta ? kMagicDelta : kMagicFull, 4);
	PutLE(out, h.format, 2);
	PutLE(out, h.flags, 2);
	PutLE(out, h.zone_id, 4);
	PutLE(out, h.instance_id, 4);
	PutLE(out, h.instance_version, 2);
	PutLE(out, 0, 2); // reserved
	PutLE(out, h.epoch, 8);
	PutLE(out, h.seq, 8);
	PutLE(out, h.base_seq, 8);
	PutLE(out, h.content_set_id, 8);
	PutLE(out, h.content_version, 4);
	PutLE(out, h.content_build_hash, 8);
	out.append(reinterpret_cast<const char *>(h.build_sha.data()), h.build_sha.size());
	PutLE(out, h.wall_ms, 8);
	PutLE(out, h.state_digest, 8);
	PutLE(out, h.record_count, 4);
	PutLE(out, h.section_count, 2);
}

void ReadHeader(const char *p, Header &h)
{
	h.delta              = GetLE(p + 0, 4) == kMagicDelta;
	h.format             = static_cast<uint16>(GetLE(p + 4, 2));
	h.flags              = static_cast<uint16>(GetLE(p + 6, 2));
	h.zone_id            = static_cast<uint32>(GetLE(p + 8, 4));
	h.instance_id        = static_cast<uint32>(GetLE(p + 12, 4));
	h.instance_version   = static_cast<uint16>(GetLE(p + 16, 2));
	h.epoch              = GetLE(p + 20, 8);
	h.seq                = GetLE(p + 28, 8);
	h.base_seq           = GetLE(p + 36, 8);
	h.content_set_id     = GetLE(p + 44, 8);
	h.content_version    = static_cast<uint32>(GetLE(p + 52, 4));
	h.content_build_hash = GetLE(p + 56, 8);
	std::memcpy(h.build_sha.data(), p + 64, h.build_sha.size());
	h.wall_ms            = GetLE(p + 84, 8);
	h.state_digest       = GetLE(p + 92, 8);
	h.record_count       = static_cast<uint32>(GetLE(p + 100, 4));
	h.section_count      = static_cast<uint16>(GetLE(p + 104, 2));
}

// One field's key and value from the front of `in`. Nested lists are walked (and their fields checked) to find their
// end. False with a reason on anything malformed.
bool TakeField(std::string_view &in, Field &f, std::string &error, int depth);

// Checks a field list without keeping it.
bool ValidateFields(std::string_view in, std::string &error, int depth)
{
	if (depth > kMaxNesting) {
		error = "fields nested too deep";
		return false;
	}
	uint32 last = 0;
	while (!in.empty()) {
		Field f;
		if (!TakeField(in, f, error, depth)) {
			return false;
		}
		if (f.tag <= last) {
			error = "field tags out of order or repeated (tag " + std::to_string(f.tag) + ")";
			return false;
		}
		last = f.tag;
	}
	return true;
}

// One nested record (kind, length, fields) from the front of `in`.
bool TakeNestedRecord(std::string_view &in, uint32 &kind, std::string_view &fields, std::string &error, int depth)
{
	uint64 k = 0;
	uint64 len = 0;
	std::string_view p = in;
	if (!GetVarint(p, k) || k > 0xFFFFFFFFull || !GetVarint(p, len)) {
		error = "nested record header truncated";
		return false;
	}
	if (len > p.size()) {
		error = "nested record length past the end";
		return false;
	}
	fields = p.substr(0, len);
	if (!ValidateFields(fields, error, depth + 1)) {
		return false;
	}
	kind = static_cast<uint32>(k);
	p.remove_prefix(len);
	in = p;
	return true;
}

bool TakeField(std::string_view &in, Field &f, std::string &error, int depth)
{
	std::string_view p = in;
	uint64 key = 0;
	if (!GetVarint(p, key)) {
		error = "field key truncated";
		return false;
	}
	const uint64 tag = key >> 3;
	const uint64 wire = key & 7;
	if (tag == 0 || tag > 0xFFFFFFFFull) {
		error = "field tag out of range";
		return false;
	}
	if (wire > kWireNested) {
		error = "unknown wire type " + std::to_string(wire);
		return false;
	}
	f.tag = static_cast<uint32>(tag);
	f.wire = static_cast<Wire>(wire);
	f.value = 0;
	f.bytes = {};
	f.count = 0;
	switch (f.wire) {
		case kWireVarint:
		case kWireSint:
			if (!GetVarint(p, f.value)) {
				error = "field value truncated";
				return false;
			}
			break;
		case kWireFixed32:
			if (!TakeLE(p, 4, f.value)) {
				error = "fixed32 value truncated";
				return false;
			}
			break;
		case kWireFixed64:
			if (!TakeLE(p, 8, f.value)) {
				error = "fixed64 value truncated";
				return false;
			}
			break;
		case kWireBytes: {
			uint64 len = 0;
			if (!GetVarint(p, len) || len > p.size()) {
				error = "bytes field length past the end";
				return false;
			}
			f.bytes = p.substr(0, len);
			p.remove_prefix(len);
			break;
		}
		case kWireNested: {
			uint64 count = 0;
			if (!GetVarint(p, count)) {
				error = "nested count truncated";
				return false;
			}
			// Each nested record takes at least 2 bytes, so a count beyond that is past the end.
			if (count > p.size() / 2) {
				error = "nested count past the end";
				return false;
			}
			std::string_view list = p;
			for (uint64 i = 0; i < count; ++i) {
				uint32 kind = 0;
				std::string_view fields;
				if (!TakeNestedRecord(p, kind, fields, error, depth)) {
					return false;
				}
			}
			f.count = count;
			f.bytes = list.substr(0, list.size() - p.size());
			break;
		}
	}
	in = p;
	return true;
}

bool DecodeUidSet(std::string_view fields, std::vector<uint64> &uids, std::string &error)
{
	FieldView view;
	if (!view.Parse(fields, error)) {
		return false;
	}
	if (view.Has(kTagUidSetUids) && view.all().at(kTagUidSetUids).wire != kWireBytes) {
		error = "uid set: tag 1 is not bytes";
		return false;
	}
	std::string_view packed = view.Bytes(kTagUidSetUids);
	uids.clear();
	uint64 prev = 0;
	bool first = true;
	while (!packed.empty()) {
		uint64 d = 0;
		if (!GetVarint(packed, d)) {
			error = "uid set truncated";
			return false;
		}
		if (!first && d == 0) {
			error = "uid set not strictly ascending";
			return false;
		}
		if (d > ~0ull - prev) {
			error = "uid set overflows 64 bits";
			return false;
		}
		prev += d;
		uids.push_back(prev);
		first = false;
	}
	return true;
}

bool ParseRecords(std::string_view in, uint64 count, SectionData &section, std::string &error)
{
	// Each record takes at least 2 bytes (op, length).
	if (count > in.size() / 2) {
		error = "record count past the end of the section";
		return false;
	}
	section.records.reserve(static_cast<size_t>(count));
	// Canonical order, as the writer enforces it: upserts and removes in strictly ascending uid (so no uid twice),
	// at most one uid set, anywhere in the section.
	bool   has_uid  = false;
	bool   has_set  = false;
	uint64 last_uid = 0;
	for (uint64 i = 0; i < count; ++i) {
		Record r;
		uint64 op = 0;
		if (!TakeLE(in, 1, op)) {
			error = "record truncated";
			return false;
		}
		if (op < kOpUpsert || op > kOpUidSet) {
			error = "unknown record op " + std::to_string(op);
			return false;
		}
		r.op = static_cast<Op>(op);
		if (r.op != kOpUidSet) {
			uint64 kind = 0;
			if (!TakeLE(in, 8, r.uid) || !GetVarint(in, kind)) {
				error = "record header truncated";
				return false;
			}
			if (kind > 0xFFFFFFFFull) {
				error = "record kind out of range";
				return false;
			}
			r.kind = static_cast<uint32>(kind);
			if (r.op == kOpRemove && r.kind != 0) {
				error = "remove record with a kind";
				return false;
			}
			if (has_uid && r.uid <= last_uid) {
				error = "uid " + std::to_string(r.uid) + " out of order or repeated";
				return false;
			}
			has_uid  = true;
			last_uid = r.uid;
		} else {
			if (has_set) {
				error = "second uid set";
				return false;
			}
			has_set = true;
		}
		uint64 len = 0;
		if (!GetVarint(in, len) || len > in.size()) {
			error = "record length past the end of the section";
			return false;
		}
		std::string_view fields = in.substr(0, len);
		in.remove_prefix(len);
		switch (r.op) {
			case kOpUpsert:
				if (!ValidateFields(fields, error, 0)) {
					error = "record " + std::to_string(r.uid) + ": " + error;
					return false;
				}
				r.fields.assign(fields);
				break;
			case kOpRemove:
				if (!fields.empty()) {
					error = "remove record with fields";
					return false;
				}
				break;
			case kOpUidSet:
				if (!DecodeUidSet(fields, r.uids, error)) {
					return false;
				}
				r.fields.assign(fields);
				break;
		}
		section.records.push_back(std::move(r));
	}
	if (!in.empty()) {
		error = "section length does not match its records";
		return false;
	}
	return true;
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------------
// Schema helpers

const SectionDef *FindSection(uint16 id)
{
	for (const auto &s : kSections) {
		if (s.id == id) {
			return &s;
		}
	}
	return nullptr;
}

std::string SectionName(uint16 id)
{
	const SectionDef *s = FindSection(id);
	return s ? std::string(s->name) : "section" + std::to_string(id);
}

bool CanReadMajor(uint16 section, uint8 major)
{
	for (const auto &m : kReadableMajors) {
		if (m.section == section && m.major == major) {
			return true;
		}
	}
	return false;
}

const char *WireName(Wire wire)
{
	switch (wire) {
		case kWireVarint: return "varint";
		case kWireSint: return "sint";
		case kWireFixed32: return "fixed32";
		case kWireFixed64: return "fixed64";
		case kWireBytes: return "bytes";
		case kWireNested: return "nested";
	}
	return "?";
}

bool ParseWireName(const char *text, size_t len, Wire &out)
{
	const std::string_view t(text, len);
	for (uint8 w = kWireVarint; w <= kWireNested; ++w) {
		if (t == WireName(static_cast<Wire>(w))) {
			out = static_cast<Wire>(w);
			return true;
		}
	}
	return false;
}

// ---------------------------------------------------------------------------------------------------------------------
// Header helpers, varints, FNV

bool SetBuildShaHex(Header &header, std::string_view hex)
{
	header.build_sha.fill(0);
	if (hex.size() != header.build_sha.size() * 2) {
		return false;
	}
	std::array<uint8, 20> sha{};
	for (size_t i = 0; i < hex.size(); ++i) {
		const char c = hex[i];
		int v;
		if (c >= '0' && c <= '9') {
			v = c - '0';
		} else if (c >= 'a' && c <= 'f') {
			v = c - 'a' + 10;
		} else if (c >= 'A' && c <= 'F') {
			v = c - 'A' + 10;
		} else {
			return false;
		}
		sha[i / 2] = static_cast<uint8>(sha[i / 2] | (v << ((i % 2) ? 0 : 4)));
	}
	header.build_sha = sha;
	return true;
}

std::string BuildShaHex(const Header &header)
{
	static const char digits[] = "0123456789abcdef";
	std::string out;
	for (uint8 b : header.build_sha) {
		out.push_back(digits[b >> 4]);
		out.push_back(digits[b & 15]);
	}
	return out;
}

void PutVarint(std::string &out, uint64 value)
{
	while (value >= 0x80) {
		out.push_back(static_cast<char>((value & 0x7F) | 0x80));
		value >>= 7;
	}
	out.push_back(static_cast<char>(value));
}

bool GetVarint(std::string_view &in, uint64 &value)
{
	uint64 v = 0;
	for (size_t i = 0; i < 10; ++i) {
		if (i >= in.size()) {
			return false;
		}
		const uint8 b = static_cast<uint8>(in[i]);
		if (i == 9 && b > 1) {
			return false; // more than 64 bits
		}
		v |= static_cast<uint64>(b & 0x7F) << (7 * i);
		if ((b & 0x80) == 0) {
			value = v;
			in.remove_prefix(i + 1);
			return true;
		}
	}
	return false;
}

uint64 Fnv1a64(std::string_view bytes, uint64 hash)
{
	for (char c : bytes) {
		hash ^= static_cast<uint8>(c);
		hash *= 0x100000001b3ull;
	}
	return hash;
}

// ---------------------------------------------------------------------------------------------------------------------
// Fields

bool Fields::Key(uint32 tag, Wire wire)
{
	if (!ok_) {
		return false;
	}
	if (tag == 0 || tag <= last_tag_) {
		ok_ = false;
		return false;
	}
	last_tag_ = tag;
	PutVarint(bytes_, (static_cast<uint64>(tag) << 3) | wire);
	return true;
}

Fields &Fields::Varint(uint32 tag, uint64 value)
{
	if (Key(tag, kWireVarint)) {
		PutVarint(bytes_, value);
	}
	return *this;
}

Fields &Fields::Sint(uint32 tag, int64 value)
{
	if (Key(tag, kWireSint)) {
		PutVarint(bytes_, ZigZag(value));
	}
	return *this;
}

Fields &Fields::Float(uint32 tag, float value)
{
	if (Key(tag, kWireFixed32)) {
		PutLE(bytes_, FloatBits(value), 4);
	}
	return *this;
}

Fields &Fields::Double(uint32 tag, double value)
{
	if (Key(tag, kWireFixed64)) {
		PutLE(bytes_, DoubleBits(value), 8);
	}
	return *this;
}

Fields &Fields::Fixed64(uint32 tag, uint64 value)
{
	if (Key(tag, kWireFixed64)) {
		PutLE(bytes_, value, 8);
	}
	return *this;
}

Fields &Fields::Bytes(uint32 tag, std::string_view value)
{
	if (Key(tag, kWireBytes)) {
		PutVarint(bytes_, value.size());
		bytes_.append(value);
	}
	return *this;
}

Fields &Fields::Nested(uint32 tag, const NestedList &list)
{
	if (!list.ok()) {
		ok_ = false;
		return *this;
	}
	if (Key(tag, kWireNested)) {
		PutVarint(bytes_, list.count());
		bytes_.append(list.bytes());
	}
	return *this;
}

Fields &Fields::FloatIf(uint32 tag, float value, float def)
{
	return FloatBits(value) == FloatBits(def) ? *this : Float(tag, value);
}

Fields &Fields::DoubleIf(uint32 tag, double value, double def)
{
	return DoubleBits(value) == DoubleBits(def) ? *this : Double(tag, value);
}

NestedList &NestedList::Add(uint32 kind, const Fields &fields)
{
	if (!fields.ok()) {
		ok_ = false;
		return *this;
	}
	PutVarint(bytes_, kind);
	PutVarint(bytes_, fields.bytes().size());
	bytes_.append(fields.bytes());
	++count_;
	return *this;
}

// ---------------------------------------------------------------------------------------------------------------------
// FieldView

bool FieldView::Parse(std::string_view fields, std::string &error, int depth)
{
	fields_.clear();
	wire_error_ = false;
	if (depth > kMaxNesting) {
		error = "fields nested too deep";
		return false;
	}
	while (!fields.empty()) {
		Field f;
		if (!TakeField(fields, f, error, depth)) {
			fields_.clear();
			return false;
		}
		if (!fields_.emplace(f.tag, f).second) {
			error = "field tag " + std::to_string(f.tag) + " repeated";
			fields_.clear();
			return false;
		}
	}
	return true;
}

const Field *FieldView::Get(uint32 tag, Wire wire) const
{
	auto it = fields_.find(tag);
	if (it == fields_.end()) {
		return nullptr;
	}
	if (it->second.wire != wire) {
		wire_error_ = true;
		return nullptr;
	}
	return &it->second;
}

uint64 FieldView::U(uint32 tag, uint64 def) const
{
	const Field *f = Get(tag, kWireVarint);
	return f ? f->value : def;
}

int64 FieldView::S(uint32 tag, int64 def) const
{
	const Field *f = Get(tag, kWireSint);
	return f ? UnZigZag(f->value) : def;
}

float FieldView::F(uint32 tag, float def) const
{
	const Field *f = Get(tag, kWireFixed32);
	if (!f) {
		return def;
	}
	const uint32 bits = static_cast<uint32>(f->value);
	float v;
	std::memcpy(&v, &bits, sizeof(v));
	return v;
}

double FieldView::D(uint32 tag, double def) const
{
	const Field *f = Get(tag, kWireFixed64);
	if (!f) {
		return def;
	}
	double v;
	std::memcpy(&v, &f->value, sizeof(v));
	return v;
}

uint64 FieldView::Fixed64(uint32 tag, uint64 def) const
{
	const Field *f = Get(tag, kWireFixed64);
	return f ? f->value : def;
}

std::string_view FieldView::Bytes(uint32 tag, std::string_view def) const
{
	const Field *f = Get(tag, kWireBytes);
	return f ? f->bytes : def;
}

bool FieldView::Nested(uint32 tag, std::vector<NestedRecord> &out) const
{
	out.clear();
	auto it = fields_.find(tag);
	if (it == fields_.end()) {
		return true;
	}
	const Field *f = Get(tag, kWireNested);
	if (!f) {
		return false;
	}
	std::string_view p = f->bytes;
	std::string error;
	for (uint64 i = 0; i < f->count; ++i) {
		NestedRecord r;
		// Already checked by Parse; the depth only bounds the walk here.
		if (!TakeNestedRecord(p, r.kind, r.fields, error, 0)) {
			out.clear();
			return false;
		}
		out.push_back(r);
	}
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// BlobWriter

void BlobWriter::Fail(std::string message)
{
	if (error_.empty()) {
		error_ = std::move(message);
	}
}

bool BlobWriter::InSection(const char *what)
{
	if (!in_section_) {
		Fail(std::string(what) + " outside a section");
		return false;
	}
	return ok();
}

void BlobWriter::BeginSection(uint16 id, uint8 major, uint8 minor, uint8 flags)
{
	if (!ok()) {
		return;
	}
	if (in_section_) {
		Fail("section " + std::to_string(id) + " begun before section " + std::to_string(section_id_) + " ended");
		return;
	}
	if (id == 0 || id <= last_section_id_) {
		Fail("section " + std::to_string(id) + " out of order");
		return;
	}
	in_section_ = true;
	section_id_ = id;
	section_major_ = major;
	section_minor_ = minor;
	section_flags_ = flags;
	section_records_.clear();
	section_count_records_ = 0;
	section_has_uid_ = false;
	section_has_uid_set_ = false;
	section_last_uid_ = 0;
}

void BlobWriter::BeginSection(uint16 id, uint8 extra_flags)
{
	const SectionDef *def = FindSection(id);
	if (!def) {
		Fail("unknown section " + std::to_string(id));
		return;
	}
	BeginSection(id, def->major, def->minor, static_cast<uint8>((def->droppable ? kSectionDroppable : 0) | extra_flags));
}

void BlobWriter::Record(uint8 op, uint64 uid, uint32 kind, std::string_view fields)
{
	if (!InSection("record")) {
		return;
	}
	if (section_has_uid_ && uid <= section_last_uid_) {
		Fail("section " + std::to_string(section_id_) + ": uid " + std::to_string(uid) + " out of order");
		return;
	}
	section_has_uid_ = true;
	section_last_uid_ = uid;
	PutU8(section_records_, op);
	PutLE(section_records_, uid, 8);
	PutVarint(section_records_, kind);
	PutVarint(section_records_, fields.size());
	section_records_.append(fields);
	++section_count_records_;
}

void BlobWriter::Upsert(uint64 uid, uint32 kind, const Fields &fields)
{
	if (!fields.ok()) {
		Fail("record " + std::to_string(uid) + ": fields out of tag order");
		return;
	}
	Record(kOpUpsert, uid, kind, fields.bytes());
}

void BlobWriter::UpsertRaw(uint64 uid, uint32 kind, std::string_view fields)
{
	Record(kOpUpsert, uid, kind, fields);
}

void BlobWriter::Remove(uint64 uid)
{
	Record(kOpRemove, uid, 0, {});
}

void BlobWriter::UidSet(const std::vector<uint64> &sorted_uids)
{
	if (!InSection("uid set")) {
		return;
	}
	if (section_has_uid_set_) {
		Fail("section " + std::to_string(section_id_) + ": second uid set");
		return;
	}
	section_has_uid_set_ = true;
	std::string packed;
	uint64 prev = 0;
	for (size_t i = 0; i < sorted_uids.size(); ++i) {
		if (i > 0 && sorted_uids[i] <= prev) {
			Fail("section " + std::to_string(section_id_) + ": uid set not strictly ascending");
			return;
		}
		PutVarint(packed, sorted_uids[i] - (i > 0 ? prev : 0));
		prev = sorted_uids[i];
	}
	Fields f;
	f.Bytes(kTagUidSetUids, packed);
	PutU8(section_records_, kOpUidSet);
	PutVarint(section_records_, f.bytes().size());
	section_records_.append(f.bytes());
	++section_count_records_;
}

void BlobWriter::EndSection()
{
	if (!InSection("section end")) {
		return;
	}
	if (sections_ == 0xFFFF) {
		Fail("too many sections");
		return;
	}
	if (section_records_.size() > 0xFFFFFFFFull) {
		Fail("section too large");
		return;
	}
	PutLE(body_, section_id_, 2);
	PutU8(body_, section_major_);
	PutU8(body_, section_minor_);
	PutU8(body_, section_flags_);
	PutVarint(body_, section_count_records_);
	PutLE(body_, section_records_.size(), 4);
	body_.append(section_records_);
	section_records_.clear();
	last_section_id_ = section_id_;
	in_section_ = false;
	++sections_;
}

std::string BlobWriter::Finish(bool compress, int level)
{
	if (in_section_) {
		Fail("section " + std::to_string(section_id_) + " not ended");
	}
	if (!ok()) {
		return {};
	}
	if (body_.size() > kMaxBodyBytes) {
		Fail("body larger than " + std::to_string(kMaxBodyBytes) + " bytes");
		return {};
	}
	Header h = header_;
	h.format = kFormat;
	h.section_count = sections_;
	h.flags = static_cast<uint16>(compress ? (h.flags | kBlobCompressed) : (h.flags & ~kBlobCompressed));

	std::string out;
	WriteHeader(out, h);
	if (compress) {
		uLongf bound = compressBound(static_cast<uLong>(body_.size()));
		std::string z(bound, '\0');
		const int rc = compress2(
			reinterpret_cast<Bytef *>(z.data()), &bound,
			reinterpret_cast<const Bytef *>(body_.data()), static_cast<uLong>(body_.size()),
			std::clamp(level, 0, 9)
		);
		if (rc != Z_OK) {
			Fail("zlib compress failed (" + std::to_string(rc) + ")");
			return {};
		}
		z.resize(bound);
		PutLE(out, body_.size(), 4);
		out.append(z);
	} else {
		out.append(body_);
	}
	PutLE(out, Crc(out), 4);
	return out;
}

std::string CompressBlob(std::string_view blob, int level, std::string &error)
{
	Header h;
	if (!PeekHeader(blob, h, error)) {
		return {};
	}
	if (h.flags & kBlobCompressed) {
		return std::string(blob);
	}
	const std::string_view body = blob.substr(kHeaderSize, blob.size() - kHeaderSize - kCrcSize);
	if (Crc(blob.substr(0, blob.size() - kCrcSize)) != static_cast<uint32>(GetLE(blob.data() + blob.size() - kCrcSize, 4))) {
		error = "bad CRC";
		return {};
	}
	h.flags = static_cast<uint16>(h.flags | kBlobCompressed);
	std::string out;
	WriteHeader(out, h);
	uLongf bound = compressBound(static_cast<uLong>(body.size()));
	std::string z(bound, '\0');
	const int rc = compress2(reinterpret_cast<Bytef *>(z.data()), &bound, reinterpret_cast<const Bytef *>(body.data()),
		static_cast<uLong>(body.size()), std::clamp(level, 0, 9));
	if (rc != Z_OK) {
		error = "zlib compress failed (" + std::to_string(rc) + ")";
		return {};
	}
	z.resize(bound);
	PutLE(out, body.size(), 4);
	out.append(z);
	PutLE(out, Crc(out), 4);
	return out;
}

// ---------------------------------------------------------------------------------------------------------------------
// Parsing

bool PeekHeader(std::string_view bytes, Header &out, std::string &error)
{
	if (bytes.size() < kHeaderSize + kCrcSize) {
		error = "blob shorter than its header";
		return false;
	}
	const uint32 magic = static_cast<uint32>(GetLE(bytes.data(), 4));
	if (magic != kMagicFull && magic != kMagicDelta) {
		error = "not a zone state blob (bad magic)";
		return false;
	}
	ReadHeader(bytes.data(), out);
	if (out.format != kFormat) {
		error = "unknown container format " + std::to_string(out.format);
		return false;
	}
	return true;
}

bool ParseBlob(std::string_view bytes, Blob &out, std::string &error)
{
	out = Blob{};
	if (!PeekHeader(bytes, out.header, error)) {
		return false;
	}
	const std::string_view signed_part = bytes.substr(0, bytes.size() - kCrcSize);
	const uint32 crc = static_cast<uint32>(GetLE(bytes.data() + signed_part.size(), 4));
	if (Crc(signed_part) != crc) {
		error = "CRC mismatch";
		return false;
	}

	std::string_view body = signed_part.substr(kHeaderSize);
	std::string inflated;
	if (out.header.flags & kBlobCompressed) {
		uint64 raw_len = 0;
		if (!TakeLE(body, 4, raw_len)) {
			error = "compressed body truncated";
			return false;
		}
		if (raw_len > kMaxBodyBytes) {
			error = "compressed body inflates past the limit";
			return false;
		}
		// Deflate cannot do better than about 1032:1, so a stated length past that is a lie: refuse it before
		// allocating the buffer.
		if (raw_len > static_cast<uint64>(body.size()) * kMaxInflateRatio + kInflateSlack) {
			error = "compressed body states a length its bytes cannot inflate to";
			return false;
		}
		inflated.resize(static_cast<size_t>(raw_len));
		uLongf dest_len = static_cast<uLongf>(raw_len);
		uLong src_len = static_cast<uLong>(body.size());
		const int rc = uncompress2(
			reinterpret_cast<Bytef *>(inflated.data()), &dest_len,
			reinterpret_cast<const Bytef *>(body.data()), &src_len
		);
		if (rc != Z_OK || dest_len != raw_len || src_len != body.size()) {
			error = "compressed body does not inflate to its stated length";
			return false;
		}
		body = inflated;
	} else if (body.size() > kMaxBodyBytes) {
		error = "body larger than the limit";
		return false;
	}

	out.sections.reserve(std::min<size_t>(out.header.section_count, body.size() / 9 + 1));
	uint16 last_id = 0;
	for (uint16 i = 0; i < out.header.section_count; ++i) {
		SectionData s;
		uint64 id = 0, major = 0, minor = 0, flags = 0, count = 0, length = 0;
		if (!TakeLE(body, 2, id) || !TakeLE(body, 1, major) || !TakeLE(body, 1, minor) || !TakeLE(body, 1, flags) ||
			!GetVarint(body, count) || !TakeLE(body, 4, length)) {
			error = "section header truncated";
			return false;
		}
		if (id == 0 || id <= last_id) {
			error = "section " + std::to_string(id) + " out of order";
			return false;
		}
		if (length > body.size()) {
			error = "section " + std::to_string(id) + " length past the end";
			return false;
		}
		s.id = static_cast<uint16>(id);
		s.major = static_cast<uint8>(major);
		s.minor = static_cast<uint8>(minor);
		s.flags = static_cast<uint8>(flags);
		if (!ParseRecords(body.substr(0, length), count, s, error)) {
			error = "section " + std::to_string(id) + ": " + error;
			return false;
		}
		body.remove_prefix(length);
		last_id = s.id;
		out.sections.push_back(std::move(s));
	}
	if (!body.empty()) {
		error = "bytes after the last section";
		return false;
	}
	return true;
}

bool CheckSections(Blob &blob, std::vector<std::string> &dropped, std::string &error)
{
	std::vector<SectionData> kept;
	kept.reserve(blob.sections.size());
	for (auto &s : blob.sections) {
		if (CanReadMajor(s.id, s.major)) {
			kept.push_back(std::move(s));
			continue;
		}
		const std::string what = "section " + SectionName(s.id) + " (" + std::to_string(s.id) + ") major " +
			std::to_string(s.major);
		if (!s.droppable()) {
			error = what + " cannot be read by this build";
			return false;
		}
		dropped.push_back("dropped " + what + ", " + std::to_string(s.records.size()) + " records");
	}
	blob.sections = std::move(kept);
	return true;
}

bool ResealCrc(std::string &blob)
{
	if (blob.size() < kHeaderSize + kCrcSize) {
		return false;
	}
	const uint32 crc = Crc(std::string_view(blob).substr(0, blob.size() - kCrcSize));
	for (int i = 0; i < 4; ++i) {
		blob[blob.size() - kCrcSize + i] = static_cast<char>((crc >> (8 * i)) & 0xFF);
	}
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Digest

uint64 RecordHash(uint16 section, uint64 uid, uint32 kind, std::string_view fields)
{
	std::string head;
	PutLE(head, section, 2);
	PutLE(head, uid, 8);
	PutVarint(head, kind);
	return Fnv1a64(fields, Fnv1a64(head));
}

void StateDigest::Upsert(uint16 section, uint64 uid, uint32 kind, std::string_view fields)
{
	const uint64 h = RecordHash(section, uid, kind, fields);
	auto [it, inserted] = hashes_.try_emplace({section, uid}, h);
	if (!inserted) {
		digest_ -= it->second;
		it->second = h;
	}
	digest_ += h;
}

void StateDigest::Remove(uint16 section, uint64 uid)
{
	auto it = hashes_.find({section, uid});
	if (it == hashes_.end()) {
		return;
	}
	digest_ -= it->second;
	hashes_.erase(it);
}

void StateDigest::Clear()
{
	hashes_.clear();
	digest_ = 0;
}

uint64 StateDigest::Recompute() const
{
	uint64 sum = 0;
	for (const auto &[key, h] : hashes_) {
		sum += h;
	}
	return sum;
}

// ---------------------------------------------------------------------------------------------------------------------
// RecordMap

void RecordMap::Put(SectionState &state, uint16 id, uint64 uid, uint32 kind, const std::string &fields)
{
	Entry &e = state.records[uid];
	e.kind = kind;
	e.fields = fields;
	digest_.Upsert(id, uid, kind, fields);
}

void RecordMap::Erase(SectionState &state, uint16 id, uint64 uid)
{
	if (state.records.erase(uid) != 0) {
		digest_.Remove(id, uid);
	}
}

bool RecordMap::ApplySection(const SectionData &section, bool full)
{
	if (section.gone()) {
		// S5-19: a section that left the writer's state (a delta only, and nothing in it)
		if (full || !section.records.empty()) {
			return false;
		}
		auto it = sections_.find(section.id);
		if (it != sections_.end()) {
			for (const auto &[uid, e] : it->second.records) {
				digest_.Remove(section.id, uid);
			}
			sections_.erase(it);
		}
		return true;
	}
	auto [it, inserted] = sections_.try_emplace(section.id);
	SectionState &state = it->second;
	if (!inserted && state.major != section.major) {
		return false;
	}
	state.major = section.major;
	state.minor = section.minor;
	state.flags = static_cast<uint8>(section.flags & kSectionDroppable);
	if (!full && section.replace()) {
		for (const auto &[uid, e] : state.records) {
			digest_.Remove(section.id, uid);
		}
		state.records.clear();
	}
	for (const Record &r : section.records) {
		switch (r.op) {
			case kOpUpsert:
				Put(state, section.id, r.uid, r.kind, r.fields);
				break;
			case kOpRemove:
				if (full) {
					return false;
				}
				Erase(state, section.id, r.uid);
				break;
			case kOpUidSet:
				for (auto rit = state.records.begin(); rit != state.records.end();) {
					if (std::binary_search(r.uids.begin(), r.uids.end(), rit->first)) {
						++rit;
					} else {
						digest_.Remove(section.id, rit->first);
						rit = state.records.erase(rit);
					}
				}
				break;
		}
	}
	return true;
}

RecordMap::Result RecordMap::Check(const Header &header)
{
	if (digest_.digest() != header.state_digest || digest_.count() != header.record_count) {
		broken_ = true;
		return Result::DigestMismatch;
	}
	return Result::Ok;
}

RecordMap::Result RecordMap::LoadFull(const Blob &blob)
{
	if (blob.header.delta) {
		return Result::Malformed;
	}
	sections_.clear();
	digest_.Clear();
	loaded_ = true;
	broken_ = false;
	seq_ = blob.header.seq;
	for (const auto &s : blob.sections) {
		if (!ApplySection(s, true)) {
			broken_ = true;
			return Result::Malformed;
		}
	}
	return Check(blob.header);
}

RecordMap::Result RecordMap::ApplyDelta(const Blob &blob)
{
	if (!blob.header.delta) {
		return Result::Malformed;
	}
	if (!loaded_ || broken_ || blob.header.base_seq != seq_) {
		return Result::BaseMismatch;
	}
	for (const auto &s : blob.sections) {
		if (!ApplySection(s, false)) {
			broken_ = true;
			return Result::Malformed;
		}
	}
	seq_ = blob.header.seq;
	return Check(blob.header);
}

std::string RecordMap::ToFull(Header header, bool compress, int level) const
{
	// A map that was never loaded, or that failed a check, holds a state no writer vouched for: writing it out would
	// stamp it with its own digest and let it pass verification (zone-state.md 5.3).
	if (!loaded_ || broken_) {
		return {};
	}
	header.delta = false;
	header.base_seq = 0;
	header.seq = seq_;
	header.state_digest = digest_.digest();
	header.record_count = digest_.count();
	BlobWriter w(header);
	for (const auto &[id, state] : sections_) {
		w.BeginSection(id, state.major, state.minor, state.flags);
		for (const auto &[uid, e] : state.records) {
			w.UpsertRaw(uid, e.kind, e.fields);
		}
		w.EndSection();
	}
	return w.Finish(compress, level);
}

const RecordMap::Entry *RecordMap::Find(uint16 section, uint64 uid) const
{
	auto s = sections_.find(section);
	if (s == sections_.end()) {
		return nullptr;
	}
	auto r = s->second.records.find(uid);
	return r == s->second.records.end() ? nullptr : &r->second;
}

size_t RecordMap::SectionSize(uint16 section) const
{
	auto s = sections_.find(section);
	return s == sections_.end() ? 0 : s->second.records.size();
}

// ---------------------------------------------------------------------------------------------------------------------
// Tag lock

bool ParseTagLock(std::string_view text, std::vector<TagLockEntry> &out, std::string &error)
{
	out.clear();
	int line_no = 0;
	while (!text.empty()) {
		const size_t nl = text.find('\n');
		std::string_view line = text.substr(0, nl);
		text.remove_prefix(nl == std::string_view::npos ? text.size() : nl + 1);
		++line_no;
		const size_t hash = line.find('#');
		if (hash != std::string_view::npos) {
			line = line.substr(0, hash);
		}
		std::vector<std::string_view> tokens;
		size_t i = 0;
		while (i < line.size()) {
			while (i < line.size() && (line[i] == ' ' || line[i] == '\t' || line[i] == '\r')) {
				++i;
			}
			const size_t start = i;
			while (i < line.size() && line[i] != ' ' && line[i] != '\t' && line[i] != '\r') {
				++i;
			}
			if (i > start) {
				tokens.push_back(line.substr(start, i - start));
			}
		}
		if (tokens.empty()) {
			continue;
		}
		const std::string where = "tags.lock line " + std::to_string(line_no);
		if (tokens.size() != 5) {
			error = where + ": expected <section> <kind> <tag> <wire> <name>";
			return false;
		}
		uint64 nums[3];
		for (int n = 0; n < 3; ++n) {
			if (tokens[n].empty() || tokens[n].size() > 10) {
				error = where + ": bad number";
				return false;
			}
			uint64 v = 0;
			for (char c : tokens[n]) {
				if (c < '0' || c > '9') {
					error = where + ": bad number";
					return false;
				}
				v = v * 10 + static_cast<uint64>(c - '0');
			}
			nums[n] = v;
		}
		if (nums[0] > 0xFFFF || nums[1] > 0xFFFFFFFFull || nums[2] == 0 || nums[2] > 0xFFFFFFFFull) {
			error = where + ": number out of range";
			return false;
		}
		TagLockEntry e;
		e.section = static_cast<uint16>(nums[0]);
		e.kind = static_cast<uint32>(nums[1]);
		e.tag = static_cast<uint32>(nums[2]);
		if (!ParseWireName(tokens[3].data(), tokens[3].size(), e.wire)) {
			error = where + ": unknown wire type '" + std::string(tokens[3]) + "'";
			return false;
		}
		e.name.assign(tokens[4]);
		e.line = line_no;
		out.push_back(std::move(e));
	}
	return true;
}

std::vector<std::string> CheckTagLock(
	const std::vector<TagLockEntry> &lock,
	const TagDef *live, size_t live_count,
	const TagDef *retired, size_t retired_count
)
{
	using Key = std::tuple<uint16, uint32, uint32>;
	std::vector<std::string> problems;
	auto describe = [](uint16 s, uint32 k, uint32 t) {
		return "section " + std::to_string(s) + " kind " + std::to_string(k) + " tag " + std::to_string(t);
	};

	std::map<Key, const TagLockEntry *> locked;
	for (const auto &e : lock) {
		if (!locked.emplace(Key{e.section, e.kind, e.tag}, &e).second) {
			problems.push_back("tags.lock line " + std::to_string(e.line) + ": " + describe(e.section, e.kind, e.tag) +
				" listed twice");
		}
	}

	std::set<Key> retired_keys;
	for (size_t i = 0; i < retired_count; ++i) {
		const TagDef &t = retired[i];
		const Key k{t.section, t.kind, t.tag};
		retired_keys.insert(k);
		auto it = locked.find(k);
		if (it == locked.end()) {
			problems.push_back("retired " + describe(t.section, t.kind, t.tag) + " is not in tags.lock");
		} else if (it->second->wire != t.wire) {
			problems.push_back("retired " + describe(t.section, t.kind, t.tag) + " has wire " + WireName(t.wire) +
				", tags.lock says " + WireName(it->second->wire));
		}
	}

	std::set<Key> live_keys;
	for (size_t i = 0; i < live_count; ++i) {
		const TagDef &t = live[i];
		const Key k{t.section, t.kind, t.tag};
		const std::string name = t.name ? t.name : "";
		if (t.tag == 0) {
			problems.push_back(name + ": tag 0 is not a tag");
			continue;
		}
		if (!live_keys.insert(k).second) {
			problems.push_back(describe(t.section, t.kind, t.tag) + " (" + name + ") is assigned twice in kTags");
			continue;
		}
		if (retired_keys.count(k)) {
			problems.push_back(describe(t.section, t.kind, t.tag) + " (" + name + ") reuses a retired tag");
			continue;
		}
		auto it = locked.find(k);
		if (it == locked.end()) {
			problems.push_back(describe(t.section, t.kind, t.tag) + " (" + name + ") is not in tags.lock: append \"" +
				std::to_string(t.section) + " " + std::to_string(t.kind) + " " + std::to_string(t.tag) + " " +
				WireName(t.wire) + " " + name + "\"");
			continue;
		}
		if (it->second->wire != t.wire) {
			problems.push_back(describe(t.section, t.kind, t.tag) + " (" + name + ") changed wire type from " +
				WireName(it->second->wire) + " to " + WireName(t.wire) + ": a new field needs a new tag");
		}
		if (it->second->name != name) {
			problems.push_back(describe(t.section, t.kind, t.tag) + " is \"" + name + "\" but tags.lock says \"" +
				it->second->name + "\": a tag is never reused for another field");
		}
	}

	for (const auto &[k, e] : locked) {
		if (!live_keys.count(k) && !retired_keys.count(k)) {
			problems.push_back("tags.lock line " + std::to_string(e->line) + ": " +
				describe(e->section, e->kind, e->tag) + " (" + e->name +
				") is neither live nor retired: move it to kRetiredTags, never delete it");
		}
	}
	return problems;
}

} // namespace hs::zone_state
