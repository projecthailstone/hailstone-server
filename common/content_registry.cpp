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
#include "common/content_registry.h"

#include "common/item_data.h"
#include "common/path_manager.h"
#include "common/spdat.h"

#include <fmt/format.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <filesystem>
#include <iterator>
#include <new>
#include <sstream>
#include <thread>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#else
#include <windows.h>
#endif

namespace hs::content {

namespace {

void PutU16(uint8* p, uint16 v)
{
	p[0] = static_cast<uint8>(v);
	p[1] = static_cast<uint8>(v >> 8);
}
void PutU32(uint8* p, uint32 v)
{
	for (int i = 0; i < 4; ++i) {
		p[i] = static_cast<uint8>(v >> (8 * i));
	}
}
void PutU64(uint8* p, uint64 v)
{
	for (int i = 0; i < 8; ++i) {
		p[i] = static_cast<uint8>(v >> (8 * i));
	}
}
uint16 GetU16(const uint8* p) { return static_cast<uint16>(p[0] | (p[1] << 8)); }
uint32 GetU32(const uint8* p)
{
	return static_cast<uint32>(p[0]) | (static_cast<uint32>(p[1]) << 8) | (static_cast<uint32>(p[2]) << 16) |
		(static_cast<uint32>(p[3]) << 24);
}
uint64 GetU64(const uint8* p) { return static_cast<uint64>(GetU32(p)) | (static_cast<uint64>(GetU32(p + 4)) << 32); }

std::atomic<int> g_live_mappings{0};

// The version Now() returns on a thread that has not swapped: the newest one any thread of the process swapped to
// (Registry::Instance()'s m_latest holds it).
std::atomic<const Version*> g_now{nullptr};
// The version Now() returns on this thread: its own current in Registry::Instance() (which holds it).
thread_local const Version* t_now = nullptr;
// Registry::Instance(), once made: the one registry whose thread pins end with their thread (ThreadExit).
std::atomic<Registry*> g_instance{nullptr};

// The manifest file's identity, so a cached mapping is not reused after world wrote the version again.
std::string ManifestIdentity(const std::string& path)
{
#ifdef _WIN32
	// The CRT stat has no usable inode and rounds the write time to seconds.
	const auto file = CreateFileW(std::filesystem::path(path).c_str(), FILE_READ_ATTRIBUTES,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE) {
		return {};
	}
	BY_HANDLE_FILE_INFORMATION info{};
	const bool ok = GetFileInformationByHandle(file, &info);
	CloseHandle(file);
	if (!ok) {
		return {};
	}
	return fmt::format("{}:{}:{}:{}:{}:{}:{}", info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow,
		info.nFileSizeHigh, info.nFileSizeLow, info.ftLastWriteTime.dwHighDateTime, info.ftLastWriteTime.dwLowDateTime);
#else
	struct stat st{};
	if (::stat(path.c_str(), &st) != 0) {
		return {};
	}
	return std::to_string(static_cast<unsigned long long>(st.st_ino)) + ":" +
		std::to_string(static_cast<long long>(st.st_size)) + ":" + std::to_string(static_cast<long long>(st.st_mtim.tv_sec)) +
		"." + std::to_string(static_cast<long long>(st.st_mtim.tv_nsec));
#endif
}

const char* KindPrefix(uint16 kind)
{
	switch (kind) {
		case kSegmentItemsBase: return "items.base";
		case kSegmentItemsDelta: return "items.delta";
		case kSegmentSpellsBase: return "spells.base";
		case kSegmentSpellsDelta: return "spells.delta";
		case kSegmentAa: return "aa";
		default: return nullptr;
	}
}

bool ParseU32(std::string_view s, uint32& out)
{
	if (s.empty() || s.size() > 10) {
		return false;
	}
	uint64 v = 0;
	for (char c : s) {
		if (c < '0' || c > '9') {
			return false;
		}
		v = v * 10 + static_cast<uint64>(c - '0');
	}
	if (v > 0xFFFFFFFFull) {
		return false;
	}
	out = static_cast<uint32>(v);
	return true;
}

std::string_view Trim(std::string_view s)
{
	while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r')) {
		s.remove_prefix(1);
	}
	while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) {
		s.remove_suffix(1);
	}
	return s;
}

// "<prefix>.<v>.<b>" for this kind and build; returns v.
bool ParseSegmentName(std::string_view name, uint16 kind, uint64 build, uint32& version)
{
	const std::string prefix = std::string(KindPrefix(kind)) + ".";
	if (name.size() <= prefix.size() || name.substr(0, prefix.size()) != prefix) {
		return false;
	}
	name.remove_prefix(prefix.size());
	const auto dot = name.find('.');
	if (dot == std::string_view::npos) {
		return false;
	}
	uint64 b = 0;
	if (!ParseU32(name.substr(0, dot), version) || !ParseHex16(name.substr(dot + 1), b)) {
		return false;
	}
	return b == build;
}

bool ReadTextFile(const std::string& path, std::string& out)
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

} // namespace

// ---- Header ----------------------------------------------------------------------------------------------------------

void EncodeHeader(const SegmentHeader& h, uint8* out)
{
	std::memset(out, 0, kSegmentHeaderSize);
	PutU32(out + 0, h.magic);
	PutU16(out + 4, h.format);
	PutU16(out + 6, h.kind);
	PutU64(out + 8, h.set_id);
	PutU32(out + 16, h.version);
	PutU32(out + 20, h.base_version);
	PutU32(out + 24, h.record_size);
	PutU32(out + 28, h.record_count);
	PutU32(out + 32, h.retired_count);
	PutU32(out + 36, h.max_id);
	PutU64(out + 40, h.build_hash);
	PutU64(out + 48, h.body_hash);
	PutU64(out + 56, h.body_size);
}

SegmentHeader DecodeHeader(const uint8* in)
{
	SegmentHeader h;
	h.magic         = GetU32(in + 0);
	h.format        = GetU16(in + 4);
	h.kind          = GetU16(in + 6);
	h.set_id        = GetU64(in + 8);
	h.version       = GetU32(in + 16);
	h.base_version  = GetU32(in + 20);
	h.record_size   = GetU32(in + 24);
	h.record_count  = GetU32(in + 28);
	h.retired_count = GetU32(in + 32);
	h.max_id        = GetU32(in + 36);
	h.build_hash    = GetU64(in + 40);
	h.body_hash     = GetU64(in + 48);
	h.body_size     = GetU64(in + 56);
	return h;
}

uint32 RecordSize(uint16 kind)
{
	switch (kind) {
		case kSegmentItemsBase:
		case kSegmentItemsDelta: return static_cast<uint32>(sizeof(EQ::ItemData));
		case kSegmentSpellsBase:
		case kSegmentSpellsDelta: return static_cast<uint32>(sizeof(SPDat_Spell_Struct));
		default: return 0;
	}
}

const char* SegmentKindName(uint16 kind)
{
	const char* p = KindPrefix(kind);
	return p ? p : "unknown";
}

bool CheckHeader(const SegmentHeader& h, const SegmentExpect& expect, uint64 file_size, std::string& error)
{
	if (file_size < kSegmentHeaderSize) {
		error = "file is shorter than a segment header";
		return false;
	}
	if (h.magic != kSegmentMagic) {
		error = "not a registry segment (bad magic)";
		return false;
	}
	if (h.format != kSegmentFormat) {
		error = "segment format " + std::to_string(h.format) + ", expected " + std::to_string(kSegmentFormat);
		return false;
	}
	if (h.kind != expect.kind) {
		error = std::string("segment kind ") + SegmentKindName(h.kind) + ", expected " + SegmentKindName(expect.kind);
		return false;
	}
	if (h.set_id != expect.set_id) {
		error = "segment of set " + Hex16(h.set_id) + ", expected " + Hex16(expect.set_id);
		return false;
	}
	if (h.record_size != RecordSize(expect.kind)) {
		error = "record size " + std::to_string(h.record_size) + ", this build uses " +
			std::to_string(RecordSize(expect.kind));
		return false;
	}
	if (h.build_hash != expect.build_hash) {
		error = "segment of build " + Hex16(h.build_hash) + ", expected " + Hex16(expect.build_hash);
		return false;
	}
	if (h.body_size != file_size - kSegmentHeaderSize) {
		error = "file size " + std::to_string(file_size) + " does not match header body size " +
			std::to_string(h.body_size);
		return false;
	}
	return true;
}

// ---- Names -----------------------------------------------------------------------------------------------------------

std::string Hex16(uint64 v)
{
	static const char* digits = "0123456789abcdef";
	std::string        s(16, '0');
	for (int i = 15; i >= 0; --i) {
		s[i] = digits[v & 0xF];
		v >>= 4;
	}
	return s;
}

bool ParseHex16(std::string_view s, uint64& out)
{
	if (s.size() != 16) {
		return false;
	}
	uint64 v = 0;
	for (char c : s) {
		v <<= 4;
		if (c >= '0' && c <= '9') {
			v |= static_cast<uint64>(c - '0');
		}
		else if (c >= 'a' && c <= 'f') {
			v |= static_cast<uint64>(c - 'a' + 10);
		}
		else if (c >= 'A' && c <= 'F') {
			v |= static_cast<uint64>(c - 'A' + 10);
		}
		else {
			return false;
		}
	}
	out = v;
	return true;
}

std::string SetDirName(uint64 set_id) { return Hex16(set_id); }

std::string SegmentName(uint16 kind, uint32 version, uint64 build)
{
	const char* p = KindPrefix(kind);
	return std::string(p ? p : "unknown") + "." + std::to_string(version) + "." + Hex16(build);
}

std::string ManifestName(uint32 version, uint64 build)
{
	return "v" + std::to_string(version) + "." + Hex16(build) + ".manifest";
}

// ---- Manifest and current --------------------------------------------------------------------------------------------

bool ParseManifest(std::string_view text, Manifest& out, std::string& error)
{
	Manifest m;
	bool     have_set = false, have_version = false, have_build = false;

	struct FileKey {
		const char*   key;
		uint16        kind;
		ManifestFile* file;
	};
	const FileKey files[] = {
		{"items_base", kSegmentItemsBase, &m.items_base},
		{"items_delta", kSegmentItemsDelta, &m.items_delta},
		{"spells_base", kSegmentSpellsBase, &m.spells_base},
		{"spells_delta", kSegmentSpellsDelta, &m.spells_delta},
		{"aa", kSegmentAa, &m.aa},
	};

	size_t line_no = 0;
	while (!text.empty()) {
		const auto       nl   = text.find('\n');
		std::string_view line = Trim(text.substr(0, nl));
		text.remove_prefix(nl == std::string_view::npos ? text.size() : nl + 1);
		++line_no;
		if (line.empty() || line.front() == '#') {
			continue;
		}
		const auto eq = line.find('=');
		if (eq == std::string_view::npos || eq == 0) {
			error = "manifest line " + std::to_string(line_no) + ": not key=value";
			return false;
		}
		const std::string_view key   = Trim(line.substr(0, eq));
		const std::string_view value = Trim(line.substr(eq + 1));
		const std::string      where = "manifest line " + std::to_string(line_no) + " (" + std::string(key) + ")";

		if (key == "set") {
			if (!ParseHex16(value, m.set_id)) {
				error = where + ": set is not 16 hex digits";
				return false;
			}
			have_set = true;
		}
		else if (key == "version") {
			if (!ParseU32(value, m.version)) {
				error = where + ": version is not a number";
				return false;
			}
			have_version = true;
		}
		else if (key == "build_hash") {
			if (!ParseHex16(value, m.build_hash)) {
				error = where + ": build_hash is not 16 hex digits";
				return false;
			}
			have_build = true;
		}
		else {
			const FileKey* fk = nullptr;
			for (const auto& f : files) {
				if (key == f.key) {
					fk = &f;
				}
			}
			if (!fk) {
				continue; // unknown keys are ignored
			}
			const auto sp = value.find(' ');
			if (sp == std::string_view::npos) {
				error = where + ": expected '<file> <body hash>'";
				return false;
			}
			const std::string_view name = Trim(value.substr(0, sp));
			if (!ParseHex16(Trim(value.substr(sp + 1)), fk->file->body_hash)) {
				error = where + ": body hash is not 16 hex digits";
				return false;
			}
			if (fk->file->present) {
				error = where + ": given twice";
				return false;
			}
			fk->file->present = true;
			fk->file->name    = std::string(name);
		}
	}

	if (!have_set || !have_version || !have_build) {
		error = "manifest lacks set, version or build_hash";
		return false;
	}
	for (const auto& f : files) {
		if (!f.file->present) {
			if (f.kind == kSegmentItemsDelta || f.kind == kSegmentSpellsDelta) {
				continue;
			}
			error = std::string("manifest lacks ") + f.key;
			return false;
		}
		if (!ParseSegmentName(f.file->name, f.kind, m.build_hash, f.file->version)) {
			error = std::string("manifest ") + f.key + " names '" + f.file->name + "', not a " +
				KindPrefix(f.kind) + " file of build " + Hex16(m.build_hash);
			return false;
		}
		const bool base = f.kind == kSegmentItemsBase || f.kind == kSegmentSpellsBase;
		if (base ? f.file->version > m.version : f.file->version != m.version) {
			error = std::string("manifest ") + f.key + " is for version " + std::to_string(f.file->version) +
				", manifest version " + std::to_string(m.version);
			return false;
		}
	}

	out = std::move(m);
	return true;
}

std::string FormatManifest(const Manifest& m)
{
	std::string s;
	s += "set=" + Hex16(m.set_id) + "\n";
	s += "version=" + std::to_string(m.version) + "\n";
	s += "build_hash=" + Hex16(m.build_hash) + "\n";
	auto file = [&](const char* key, const ManifestFile& f) {
		if (f.present) {
			s += std::string(key) + "=" + f.name + " " + Hex16(f.body_hash) + "\n";
		}
	};
	file("items_base", m.items_base);
	file("items_delta", m.items_delta);
	file("spells_base", m.spells_base);
	file("spells_delta", m.spells_delta);
	file("aa", m.aa);
	return s;
}

bool ParseCurrent(std::string_view text, CurrentLine& out, std::string& error)
{
	text = Trim(text.substr(0, text.find('\n')));
	const auto a = text.find(' ');
	const auto b = a == std::string_view::npos ? a : text.find(' ', a + 1);
	if (a == std::string_view::npos || b == std::string_view::npos) {
		error = "'current' is not '<set> <version> <build hash>'";
		return false;
	}
	CurrentLine c;
	if (!ParseHex16(text.substr(0, a), c.set_id) || !ParseU32(text.substr(a + 1, b - a - 1), c.version) ||
		!ParseHex16(text.substr(b + 1), c.build_hash)) {
		error = "'current' is not '<set> <version> <build hash>'";
		return false;
	}
	out = c;
	return true;
}

std::string FormatCurrent(const CurrentLine& c)
{
	return Hex16(c.set_id) + " " + std::to_string(c.version) + " " + Hex16(c.build_hash) + "\n";
}

std::string CurrentName(uint64 build)
{
	return std::string(kCurrentName) + "." + Hex16(build);
}

namespace {

// current.<16 hex>: the build hash its name gives.
bool CurrentFileBuild(const std::string& name, uint64& build)
{
	const std::string prefix = std::string(kCurrentName) + ".";
	return name.size() == prefix.size() + 16 && name.compare(0, prefix.size(), prefix) == 0 &&
		ParseHex16(std::string_view(name).substr(prefix.size()), build);
}

bool ReadCurrentFile(const std::string& path, CurrentLine& out, std::string& why)
{
	std::string text;
	if (!ReadTextFile(path, text)) {
		why = path + " did not appear";
		return false;
	}
	if (!ParseCurrent(text, out, why)) {
		why = path + ": " + why;
		return false;
	}
	return true;
}

} // namespace

bool FindCurrent(
	const std::string& root, uint64 own, const std::function<bool(uint64)>& reads, CurrentLine& out, std::string& why)
{
	const auto readable = [&](uint64 b) { return b == own || (reads && reads(b)); };

	// 1. this build's own
	const std::string mine = root + "/" + CurrentName(own);
	std::string       own_why;
	if (ReadCurrentFile(mine, out, own_why)) {
		if (out.build_hash == own) {
			return true;
		}
		own_why = mine + " names build " + Hex16(out.build_hash) + ", not " + Hex16(own);
	}

	// 2. another build hash of this layout (world's item rules differ from this process's), the newest first
	namespace fs = std::filesystem;
	std::error_code                                ec;
	std::vector<std::pair<fs::file_time_type, fs::path>> same_layout;
	std::vector<std::string>                       other_layouts;
	for (const auto& entry : fs::directory_iterator(root, ec)) {
		const std::string name  = entry.path().filename().string();
		uint64            build = 0;
		if (!CurrentFileBuild(name, build) || build == own) {
			continue;
		}
		if (!readable(build)) {
			other_layouts.push_back(Hex16(build));
			continue;
		}
		std::error_code te;
		same_layout.emplace_back(fs::last_write_time(entry.path(), te), entry.path());
	}
	std::sort(same_layout.begin(), same_layout.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
	for (const auto& [when, path] : same_layout) {
		CurrentLine c;
		std::string ignored;
		uint64      named = 0;
		if (ReadCurrentFile(path.string(), c, ignored) && CurrentFileBuild(path.filename().string(), named) &&
			c.build_hash == named) {
			out = c;
			return true;
		}
	}

	// 3. the legacy name, written by a world from before D5-2b (and by every world for one release)
	CurrentLine legacy;
	std::string legacy_why;
	if (ReadCurrentFile(root + "/" + kCurrentName, legacy, legacy_why)) {
		if (readable(legacy.build_hash)) {
			out = legacy;
			return true;
		}
		other_layouts.push_back(Hex16(legacy.build_hash) + " (\"current\")");
	}

	why = "no content registry for this build: " + own_why;
	if (!other_layouts.empty()) {
		std::string list;
		for (const auto& b : other_layouts) {
			list += (list.empty() ? "" : ", ") + b;
		}
		why += fmt::format("; segments of build {} only, this process is build {} (another layout)", list, Hex16(own));
	}
	return false;
}

std::vector<CurrentLine> AllCurrent(const std::string& root)
{
	std::vector<CurrentLine> out;
	namespace fs = std::filesystem;
	std::error_code ec;
	for (const auto& entry : fs::directory_iterator(root, ec)) {
		const std::string name  = entry.path().filename().string();
		uint64            build = 0;
		if (name != kCurrentName && !CurrentFileBuild(name, build)) {
			continue;
		}
		CurrentLine c;
		std::string ignored;
		if (ReadCurrentFile(entry.path().string(), c, ignored)) {
			out.push_back(c);
		}
	}
	return out;
}

// ---- AAs -------------------------------------------------------------------------------------------------------------

namespace {
constexpr size_t kAaAbilityFixed = 4 + 9 * 4 + 4 + 2; // id, 9 x i32, 4 x u8, u16 name_len
constexpr size_t kAaRankSize     = 52;
constexpr size_t kAaEffectSize   = 20;
constexpr size_t kAaPrereqSize   = 12;

void AppendU32(std::string& s, uint32 v)
{
	uint8 b[4];
	PutU32(b, v);
	s.append(reinterpret_cast<const char*>(b), 4);
}
void AppendI32(std::string& s, int32 v) { AppendU32(s, static_cast<uint32>(v)); }
} // namespace

std::string SerializeAa(const AaData& aa)
{
	std::string s;
	AppendU32(s, static_cast<uint32>(aa.abilities.size()));
	for (const auto& a : aa.abilities) {
		AppendU32(s, a.id);
		for (int32 v : {a.category, a.classes, a.races, a.drakkin_heritage, a.deities, a.status, a.type, a.charges,
			 a.first_rank_id}) {
			AppendI32(s, v);
		}
		s.push_back(static_cast<char>(a.grant_only));
		s.push_back(static_cast<char>(a.enabled));
		s.push_back(static_cast<char>(a.reset_on_death));
		s.push_back(static_cast<char>(a.auto_grant_enabled));
		const uint16 len = static_cast<uint16>(std::min<size_t>(a.name.size(), 0xFFFF));
		uint8        b[2];
		PutU16(b, len);
		s.append(reinterpret_cast<const char*>(b), 2);
		s.append(a.name.data(), len);
	}
	AppendU32(s, static_cast<uint32>(aa.ranks.size()));
	for (const auto& r : aa.ranks) {
		AppendU32(s, r.id);
		for (int32 v : {r.upper_hotkey_sid, r.lower_hotkey_sid, r.title_sid, r.desc_sid, r.cost, r.level_req, r.spell,
			 r.spell_type, r.recast_time, r.expansion, r.prev_id, r.next_id}) {
			AppendI32(s, v);
		}
	}
	AppendU32(s, static_cast<uint32>(aa.effects.size()));
	for (const auto& e : aa.effects) {
		AppendU32(s, e.rank_id);
		AppendU32(s, e.slot);
		AppendI32(s, e.effect_id);
		AppendI32(s, e.base1);
		AppendI32(s, e.base2);
	}
	AppendU32(s, static_cast<uint32>(aa.prereqs.size()));
	for (const auto& p : aa.prereqs) {
		AppendU32(s, p.rank_id);
		AppendI32(s, p.aa_id);
		AppendI32(s, p.points);
	}
	return s;
}

bool ParseAa(const uint8* body, uint64 size, AaData& out, std::string& error)
{
	AaData       aa;
	uint64       at   = 0;
	auto need = [&](uint64 n) {
		if (at > size || size - at < n) {
			error = "AA segment body is truncated";
			return false;
		}
		return true;
	};
	auto count = [&](uint32& n, size_t min_each) {
		if (!need(4)) {
			return false;
		}
		n = GetU32(body + at);
		at += 4;
		if (static_cast<uint64>(n) * min_each > size - at) {
			error = "AA segment count exceeds the body";
			return false;
		}
		return true;
	};
	auto i32 = [&](uint64 off) { return static_cast<int32>(GetU32(body + off)); };

	uint32 n = 0;
	if (!count(n, kAaAbilityFixed)) {
		return false;
	}
	aa.abilities.resize(n);
	for (auto& a : aa.abilities) {
		if (!need(kAaAbilityFixed)) {
			return false;
		}
		a.id               = GetU32(body + at);
		a.category         = i32(at + 4);
		a.classes          = i32(at + 8);
		a.races            = i32(at + 12);
		a.drakkin_heritage = i32(at + 16);
		a.deities          = i32(at + 20);
		a.status           = i32(at + 24);
		a.type             = i32(at + 28);
		a.charges          = i32(at + 32);
		a.first_rank_id    = i32(at + 36);
		a.grant_only         = body[at + 40];
		a.enabled            = body[at + 41];
		a.reset_on_death     = body[at + 42];
		a.auto_grant_enabled = body[at + 43];
		const uint16 len     = GetU16(body + at + 44);
		at += kAaAbilityFixed;
		if (!need(len)) {
			return false;
		}
		a.name.assign(reinterpret_cast<const char*>(body + at), len);
		at += len;
	}
	if (!count(n, kAaRankSize)) {
		return false;
	}
	aa.ranks.resize(n);
	for (auto& r : aa.ranks) {
		r.id               = GetU32(body + at);
		r.upper_hotkey_sid = i32(at + 4);
		r.lower_hotkey_sid = i32(at + 8);
		r.title_sid        = i32(at + 12);
		r.desc_sid         = i32(at + 16);
		r.cost             = i32(at + 20);
		r.level_req        = i32(at + 24);
		r.spell            = i32(at + 28);
		r.spell_type       = i32(at + 32);
		r.recast_time      = i32(at + 36);
		r.expansion        = i32(at + 40);
		r.prev_id          = i32(at + 44);
		r.next_id          = i32(at + 48);
		at += kAaRankSize;
	}
	if (!count(n, kAaEffectSize)) {
		return false;
	}
	aa.effects.resize(n);
	for (auto& e : aa.effects) {
		e.rank_id   = GetU32(body + at);
		e.slot      = GetU32(body + at + 4);
		e.effect_id = i32(at + 8);
		e.base1     = i32(at + 12);
		e.base2     = i32(at + 16);
		at += kAaEffectSize;
	}
	if (!count(n, kAaPrereqSize)) {
		return false;
	}
	aa.prereqs.resize(n);
	for (auto& p : aa.prereqs) {
		p.rank_id = GetU32(body + at);
		p.aa_id   = i32(at + 4);
		p.points  = i32(at + 8);
		at += kAaPrereqSize;
	}
	if (at != size) {
		error = "AA segment body has trailing bytes";
		return false;
	}
	out = std::move(aa);
	return true;
}

// ---- Mapping ---------------------------------------------------------------------------------------------------------

std::shared_ptr<Mapping> Mapping::Open(const std::string& path, std::string& error)
{
	std::shared_ptr<Mapping> m(new Mapping());
	m->m_path = path;
#ifndef _WIN32
	const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		error = "cannot open " + path + ": " + std::strerror(errno);
		return nullptr;
	}
	struct stat st {};
	if (::fstat(fd, &st) != 0) {
		error = "cannot stat " + path + ": " + std::strerror(errno);
		::close(fd);
		return nullptr;
	}
	m->m_size = static_cast<uint64>(st.st_size);
	if (m->m_size > 0) {
		void* p = ::mmap(nullptr, m->m_size, PROT_READ, MAP_SHARED, fd, 0);
		if (p == MAP_FAILED) {
			error = "cannot map " + path + ": " + std::strerror(errno);
			::close(fd);
			return nullptr;
		}
		m->m_data   = static_cast<const uint8*>(p);
		m->m_mapped = true;
	}
	::close(fd);
#else
	std::string bytes;
	if (!ReadTextFile(path, bytes)) {
		error = "cannot open " + path;
		return nullptr;
	}
	m->m_size = bytes.size();
	if (m->m_size > 0) {
		auto* copy = new uint8[m->m_size];
		std::memcpy(copy, bytes.data(), m->m_size);
		m->m_data = copy;
	}
#endif
	if (m->m_size >= kSegmentHeaderSize) {
		m->m_header = DecodeHeader(m->m_data);
	}
	++g_live_mappings;
	return m;
}

Mapping::~Mapping()
{
	if (m_data) {
#ifndef _WIN32
		if (m_mapped) {
			::munmap(const_cast<uint8*>(m_data), m_size);
		}
#else
		delete[] m_data;
#endif
	}
	--g_live_mappings;
}

int Mapping::Live() { return g_live_mappings.load(); }

// ---- Version ---------------------------------------------------------------------------------------------------------

namespace {

std::shared_ptr<Mapping> OpenSegment(
	const std::string& dir, const ManifestFile& f, uint16 kind, const Manifest& m, std::string& error)
{
	auto map = Mapping::Open(dir + "/" + f.name, error);
	if (!map) {
		return nullptr;
	}
	SegmentExpect expect;
	expect.kind       = kind;
	expect.set_id     = m.set_id;
	expect.build_hash = m.build_hash;
	std::string why;
	if (!CheckHeader(map->Header(), expect, map->Size(), why)) {
		error = f.name + ": " + why;
		return nullptr;
	}
	const auto& h = map->Header();
	if (h.body_hash != f.body_hash) {
		error = f.name + ": body hash " + Hex16(h.body_hash) + " differs from the manifest's " + Hex16(f.body_hash);
		return nullptr;
	}
	if (h.version != f.version) {
		error = f.name + ": header version " + std::to_string(h.version) + " differs from its name";
		return nullptr;
	}
	const bool delta = kind == kSegmentItemsDelta || kind == kSegmentSpellsDelta;
	if (!delta && h.base_version != h.version) {
		error = f.name + ": base_version differs from version in a whole file";
		return nullptr;
	}
	return map;
}

bool SortedUnique(const uint32* ids, uint32 n)
{
	for (uint32 i = 1; i < n; ++i) {
		if (ids[i] <= ids[i - 1]) {
			return false;
		}
	}
	return true;
}

// The delta index and records of a delta file. Checks layout and order.
bool DeltaLayout(const Mapping& map, const DeltaEntry*& index, const uint8*& records, std::string& error)
{
	static_assert(sizeof(DeltaEntry) == 16, "delta index entry is 16 bytes on disk");
	const auto&  h          = map.Header();
	const uint64 index_size = static_cast<uint64>(h.record_count) * sizeof(DeltaEntry);
	const uint64 rec_at     = AlignUp(index_size);
	if (rec_at + static_cast<uint64>(h.record_count) * h.record_size != h.body_size) {
		error = map.Path() + ": delta body size does not match its record count";
		return false;
	}
	index   = reinterpret_cast<const DeltaEntry*>(map.Body());
	records = map.Body() + rec_at;
	uint32 retired = 0;
	for (uint32 i = 0; i < h.record_count; ++i) {
		if (i > 0 && index[i].id <= index[i - 1].id) {
			error = map.Path() + ": delta index is not sorted by id";
			return false;
		}
		if (index[i].flags & kDeltaRetired) {
			++retired;
		}
	}
	if (retired != h.retired_count) {
		error = map.Path() + ": retired count does not match the index";
		return false;
	}
	return true;
}

} // namespace

Pin Version::Load(const std::string& dir, const Manifest& m, std::string& error)
{
	// Bodies are not hashed, so a damaged body could still ask for a large allocation; refuse it as an error.
	try {
		return LoadUnguarded(dir, m, error);
	}
	catch (const std::bad_alloc&) {
		error = "version " + std::to_string(m.version) + " of set " + Hex16(m.set_id) + ": out of memory while loading";
	}
	catch (const std::exception& ex) {
		error = "version " + std::to_string(m.version) + " of set " + Hex16(m.set_id) + ": " + ex.what();
	}
	return nullptr;
}

Pin Version::LoadUnguarded(const std::string& dir, const Manifest& m, std::string& error)
{
	auto v            = std::make_shared<Version>();
	v->m_set          = m.set_id;
	v->m_version      = m.version;
	v->m_build        = m.build_hash;

	// Items base: the FixedMemoryHashSet image, padded, then the retired ids.
	v->m_items_base = OpenSegment(dir, m.items_base, kSegmentItemsBase, m, error);
	if (!v->m_items_base) {
		return nullptr;
	}
	{
		const auto&  h    = v->m_items_base->Header();
		const uint8* body = v->m_items_base->Body();
		if (h.body_size < 12) {
			error = m.items_base.name + ": body too small for an item image";
			return nullptr;
		}
		const uint32 offset_count = GetU32(body);
		const uint32 max_elements = GetU32(body + 4);
		const uint32 current      = GetU32(body + 8);
		const uint64 image = 12 + 4ull * offset_count + static_cast<uint64>(h.record_size) * max_elements;
		const uint64 retired_at = AlignUp(image);
		if (current > max_elements || current != h.record_count ||
			retired_at + 4ull * h.retired_count != h.body_size) {
			error = m.items_base.name + ": item image does not match its header";
			return nullptr;
		}
		v->m_base_version       = h.version;
		v->m_base_offset_count  = offset_count;
		v->m_base_elements      = current;
		v->m_base_offsets       = reinterpret_cast<const uint32*>(body + 12);
		v->m_base_records       = reinterpret_cast<const EQ::ItemData*>(body + 12 + 4ull * offset_count);
		v->m_base_retired       = reinterpret_cast<const uint32*>(body + retired_at);
		v->m_base_retired_count = h.retired_count;
		v->m_item_max_id        = offset_count > 0 ? offset_count - 1 : 0;
		if (!SortedUnique(v->m_base_retired, v->m_base_retired_count)) {
			error = m.items_base.name + ": retired ids are not sorted";
			return nullptr;
		}
	}

	if (m.items_delta.present) {
		v->m_items_delta = OpenSegment(dir, m.items_delta, kSegmentItemsDelta, m, error);
		if (!v->m_items_delta) {
			return nullptr;
		}
		const auto& h = v->m_items_delta->Header();
		if (h.base_version != v->m_base_version) {
			error = m.items_delta.name + ": lies over base " + std::to_string(h.base_version) + ", manifest base " +
				std::to_string(v->m_base_version);
			return nullptr;
		}
		const uint8* records = nullptr;
		if (!DeltaLayout(*v->m_items_delta, v->m_item_delta_index, records, error)) {
			return nullptr;
		}
		v->m_item_delta_count = h.record_count;
		v->m_item_overlay.reserve(h.record_count);
		for (uint32 i = 0; i < h.record_count; ++i) {
			const auto& e = v->m_item_delta_index[i];
			ItemSlot    slot;
			slot.rec     = reinterpret_cast<const EQ::ItemData*>(records + static_cast<uint64>(i) * h.record_size);
			slot.since   = e.version;
			slot.retired = (e.flags & kDeltaRetired) != 0;
			v->m_item_overlay[e.id] = slot;
			v->m_item_max_id        = std::max(v->m_item_max_id, e.id);
		}
	}

	// Spells base: u32 count, count records indexed by id, padded, then the retired ids.
	v->m_spells_base = OpenSegment(dir, m.spells_base, kSegmentSpellsBase, m, error);
	if (!v->m_spells_base) {
		return nullptr;
	}
	{
		const auto&  h    = v->m_spells_base->Header();
		const uint8* body = v->m_spells_base->Body();
		if (h.body_size < 4) {
			error = m.spells_base.name + ": body too small for a spell table";
			return nullptr;
		}
		const uint32 count      = GetU32(body);
		const uint64 retired_at = AlignUp(4 + static_cast<uint64>(count) * h.record_size);
		if (count > kMaxSpellId + 1) {
			error = m.spells_base.name + ": " + std::to_string(count) + " spells, more than the limit of " +
				std::to_string(kMaxSpellId + 1);
			return nullptr;
		}
		if (count != h.record_count || retired_at + 4ull * h.retired_count != h.body_size) {
			error = m.spells_base.name + ": spell table does not match its header";
			return nullptr;
		}
		const auto* recs    = reinterpret_cast<const SPDat_Spell_Struct*>(body + 4);
		const auto* retired = reinterpret_cast<const uint32*>(body + retired_at);
		if (!SortedUnique(retired, h.retired_count)) {
			error = m.spells_base.name + ": retired ids are not sorted";
			return nullptr;
		}
		v->m_spell_base_version = h.version;
		v->m_spell_base_count   = count;
		v->m_spell_index.resize(count); // grown below when the delta adds ids beyond the base
		for (uint32 i = 0; i < count; ++i) {
			v->m_spell_index[i].rec   = &recs[i];
			v->m_spell_index[i].since = h.version;
		}
		for (uint32 i = 0; i < h.retired_count; ++i) {
			if (retired[i] < count) {
				v->m_spell_index[retired[i]].retired = true;
			}
		}
	}

	if (m.spells_delta.present) {
		v->m_spells_delta = OpenSegment(dir, m.spells_delta, kSegmentSpellsDelta, m, error);
		if (!v->m_spells_delta) {
			return nullptr;
		}
		const auto& h = v->m_spells_delta->Header();
		if (h.base_version != v->m_spell_base_version) {
			error = m.spells_delta.name + ": lies over base " + std::to_string(h.base_version) + ", manifest base " +
				std::to_string(v->m_spell_base_version);
			return nullptr;
		}
		const uint8* records = nullptr;
		if (!DeltaLayout(*v->m_spells_delta, v->m_spell_delta_index, records, error)) {
			return nullptr;
		}
		v->m_spell_delta_count = h.record_count;
		if (h.record_count > 0) {
			const uint32 top = v->m_spell_delta_index[h.record_count - 1].id;
			if (top > kMaxSpellId) {
				error = m.spells_delta.name + ": spell id " + std::to_string(top) + " is above the limit of " +
					std::to_string(kMaxSpellId);
				return nullptr;
			}
			if (top + 1 > v->m_spell_index.size()) {
				v->m_spell_index.resize(top + 1);
			}
		}
		for (uint32 i = 0; i < h.record_count; ++i) {
			const auto& e    = v->m_spell_delta_index[i];
			auto&       slot = v->m_spell_index[e.id];
			slot.rec     = reinterpret_cast<const SPDat_Spell_Struct*>(records + static_cast<uint64>(i) * h.record_size);
			slot.since   = e.version;
			slot.retired = (e.flags & kDeltaRetired) != 0;
		}
	}

	v->m_aa_file = OpenSegment(dir, m.aa, kSegmentAa, m, error);
	if (!v->m_aa_file) {
		return nullptr;
	}
	if (!ParseAa(v->m_aa_file->Body(), v->m_aa_file->Header().body_size, v->m_aa, error)) {
		error = m.aa.name + ": " + error;
		return nullptr;
	}
	// The AA rows are copied out; the file need not stay mapped.
	v->m_aa_file.reset();

	return v;
}

const EQ::ItemData* Version::BaseItem(uint32 id) const
{
	if (!m_base_offsets || id >= m_base_offset_count) {
		return nullptr;
	}
	const uint32 at = m_base_offsets[id];
	if (at == 0xFFFFFFFFu || at >= m_base_elements) {
		return nullptr;
	}
	return &m_base_records[at];
}

bool Version::BaseItemRetired(uint32 id) const
{
	return std::binary_search(m_base_retired, m_base_retired + m_base_retired_count, id);
}

const EQ::ItemData* Version::Item(uint32 id) const
{
	if (id == 0) {
		return nullptr;
	}
	if (!m_item_overlay.empty()) {
		const auto it = m_item_overlay.find(id);
		if (it != m_item_overlay.end()) {
			return it->second.rec;
		}
	}
	return BaseItem(id);
}

bool Version::ItemRetired(uint32 id) const
{
	if (!m_item_overlay.empty()) {
		const auto it = m_item_overlay.find(id);
		if (it != m_item_overlay.end()) {
			return it->second.retired;
		}
	}
	return m_base_retired_count > 0 && BaseItemRetired(id);
}

uint32 Version::ItemSince(uint32 id) const
{
	if (!m_item_overlay.empty()) {
		const auto it = m_item_overlay.find(id);
		if (it != m_item_overlay.end()) {
			return it->second.since;
		}
	}
	return BaseItem(id) ? m_base_version : 0;
}

const EQ::ItemData* Version::NextItem(uint32* id) const
{
	if (!id) {
		return nullptr;
	}
	while (*id <= m_item_max_id) {
		const EQ::ItemData* item = Item(*id);
		++(*id);
		if (item) {
			return item;
		}
		if (*id == 0) { // wrapped
			break;
		}
	}
	return nullptr;
}

const SPDat_Spell_Struct& Version::Spell(int32 id) const
{
	static const SPDat_Spell_Struct kNoSpell{};
	if (id < 0 || static_cast<size_t>(id) >= m_spell_index.size() || !m_spell_index[id].rec) {
		return kNoSpell;
	}
	return *m_spell_index[id].rec;
}

bool Version::SpellRetired(int32 id) const
{
	return id >= 0 && static_cast<size_t>(id) < m_spell_index.size() && m_spell_index[id].retired;
}

uint32 Version::SpellSince(int32 id) const
{
	if (id < 0 || static_cast<size_t>(id) >= m_spell_index.size() || !m_spell_index[id].rec) {
		return 0;
	}
	return m_spell_index[id].since;
}

namespace {
std::vector<uint32> ChangedSince(const DeltaEntry* index, uint32 count, uint32 base, uint32 now, uint32 v, bool* all)
{
	std::vector<uint32> ids;
	const bool          before_base = v < base;
	if (all) {
		*all = before_base;
	}
	if (before_base || v >= now) {
		return ids;
	}
	for (uint32 i = 0; i < count; ++i) {
		if (index[i].version > v) {
			ids.push_back(index[i].id);
		}
	}
	return ids;
}
} // namespace

std::vector<uint32> Version::ItemsChangedSince(uint32 v, bool* all) const
{
	return ChangedSince(m_item_delta_index, m_item_delta_count, m_base_version, m_version, v, all);
}

std::vector<uint32> Version::SpellsChangedSince(uint32 v, bool* all) const
{
	return ChangedSince(m_spell_delta_index, m_spell_delta_count, m_spell_base_version, m_version, v, all);
}

// ---- Registry --------------------------------------------------------------------------------------------------------

Registry& Registry::Instance()
{
	// Never destroyed: a function-local static would be destroyed before namespace-scope globals constructed earlier
	// (entity_list and the like), and their destructors may still read Now() through GetItem or spells[].
	static Registry* r = [] {
		auto* made  = new Registry({}, true);
		g_instance.store(made, std::memory_order_release);
		return made;
	}();
	return *r;
}

namespace {

// Ends a thread's pins in the process registry when the thread ends (thread_local destructors run before the
// thread's storage goes; the registry itself is never destroyed).
struct ThreadExit {
	Registry* registry = nullptr;
	~ThreadExit()
	{
		if (registry) {
			registry->ForgetThread();
		}
	}
};
thread_local ThreadExit t_exit;

} // namespace

Registry::Registry(std::string root, bool sets_now) : m_root(std::move(root)), m_sets_now(sets_now) {}

Registry::~Registry()
{
	if (m_sets_now) {
		const Version* latest = m_latest.get();
		g_now.compare_exchange_strong(latest, nullptr);
		if (const auto* mine = MineIfAny(); mine && t_now == mine->current.get()) {
			t_now = nullptr;
		}
	}
}

Registry::ThreadPins& Registry::Mine()
{
	auto [it, added] = m_threads.try_emplace(std::this_thread::get_id());
	if (added && this == g_instance.load(std::memory_order_acquire)) {
		t_exit.registry = this;
	}
	return it->second;
}

const Registry::ThreadPins* Registry::MineIfAny() const
{
	auto it = m_threads.find(std::this_thread::get_id());
	return it == m_threads.end() ? nullptr : &it->second;
}

void Registry::SetRoot(std::string root)
{
	std::lock_guard<std::mutex> lock(m_mutex);
	m_root = std::move(root);
}

void Registry::SetBuild(uint64 own, std::function<bool(uint64)> reads)
{
	std::lock_guard<std::mutex> lock(m_mutex);
	m_own_build = own;
	m_reads     = std::move(reads);
}

uint64 Registry::OwnBuild() const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	return m_own_build;
}

bool Registry::Reads(uint64 build) const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	return m_own_build == 0 || build == m_own_build || (m_reads && m_reads(build));
}

uint64 Registry::BuildFor(uint64 named) const
{
	if (named == 0 || Reads(named)) {
		return named;
	}
	return OwnBuild();
}

std::string Registry::Root() const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	if (!m_root.empty()) {
		return m_root;
	}
	return PathManager::Instance()->GetSharedMemoryPath() + "/content";
}

bool Registry::OpenCurrent(std::chrono::seconds wait, std::string& error)
{
	const std::string root     = Root();
	const std::string path     = root + "/" + kCurrentName;
	const auto        deadline = std::chrono::steady_clock::now() + wait;
	uint64                      own = 0;
	std::function<bool(uint64)> reads;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		own   = m_own_build;
		reads = m_reads;
	}
	for (;;) {
		// Each attempt reads "current" afresh: world may be publishing the version again (slices 2-3b rebuild
		// version 0 at every boot) or may have replaced "current" since the last attempt.
		std::string why;
		CurrentLine c;
		bool        found = false;
		if (own != 0) {
			// slice D5-2b: this build's own "current" (FindCurrent)
			found = FindCurrent(root, own, reads, c, why);
		}
		else {
			std::string text;
			if (!ReadTextFile(path, text)) {
				why = "no content registry: " + path + " did not appear";
			}
			else if (!ParseCurrent(text, c, why)) {
				why = path + ": " + why;
			}
			else {
				found = true;
			}
		}
		if (found && Prepare(c.set_id, c.version, c.build_hash, why)) {
			return SwapPrepared();
		}
		if (std::chrono::steady_clock::now() >= deadline) {
			error = why;
			return false;
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(250));
	}
}

Pin LoadPublished(const std::string& root, uint64 set, uint32 version, uint64 build, std::string& error)
{
	const std::string dir  = root + "/" + SetDirName(set);
	const std::string path = dir + "/" + ManifestName(version, build);
	std::string       text;
	if (!ReadTextFile(path, text)) {
		error = "no manifest " + path;
		return nullptr;
	}
	Manifest m;
	if (!ParseManifest(text, m, error)) {
		error = path + ": " + error;
		return nullptr;
	}
	if (m.set_id != set || m.version != version || m.build_hash != build) {
		error = path + ": names set " + Hex16(m.set_id) + " version " + std::to_string(m.version) + " build " +
			Hex16(m.build_hash);
		return nullptr;
	}
	return Version::Load(dir, m, error);
}

bool FindPublished(const std::string& root, uint64 set, uint64 build, uint32 at_most, uint32& version)
{
	const std::string dir    = root + "/" + SetDirName(set);
	const std::string suffix = "." + Hex16(build) + ".manifest";
	std::error_code   ec;
	if (!std::filesystem::is_directory(dir, ec)) {
		return false;
	}
	bool found = false;
	for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
		const std::string name = entry.path().filename().string();
		// v<version>.<build>.manifest
		if (name.size() <= suffix.size() + 1 || name[0] != 'v' ||
			name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0) {
			continue;
		}
		const std::string digits = name.substr(1, name.size() - suffix.size() - 1);
		if (digits.empty() || digits.size() > 10 ||
			digits.find_first_not_of("0123456789") != std::string::npos) {
			continue;
		}
		const uint64 v = std::stoull(digits);
		if (v > at_most) {
			continue;
		}
		if (!found || v > version) {
			version = static_cast<uint32>(v);
			found   = true;
		}
	}
	return found;
}

bool Registry::Prepare(uint64 set, uint32 version, uint64 build, std::string& error)
{
	// slice D5-2b: never map segments laid out by another build (the hash covers the field layout)
	if (!Reads(build)) {
		error = fmt::format(
			"segments of build {}, this process is build {}: another content layout, refused", Hex16(build),
			Hex16(OwnBuild())
		);
		return false;
	}
	const Key         key{set, version, build};
	const std::string manifest = Root() + "/" + SetDirName(set) + "/" + ManifestName(version, build);

	// One load at a time: a second thread preparing the same version waits and then takes the first one's mapping.
	std::lock_guard<std::mutex> load(m_load_mutex);
	const std::string           id = ManifestIdentity(manifest);
	Pin                         v;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (auto it = m_cache.find(key); it != m_cache.end()) {
			if (!id.empty() && it->second.manifest_id == id) {
				v = it->second.version.lock();
			}
			if (!v) {
				m_cache.erase(it);
			}
		}
	}
	if (!v) {
		v = LoadPublished(Root(), set, version, build, error);
		if (!v) {
			return false;
		}
	}

	Pin dropped; // a prepared version this replaces, released after the lock
	std::lock_guard<std::mutex> lock(m_mutex);
	for (auto it = m_cache.begin(); it != m_cache.end();) {
		it = it->second.version.expired() ? m_cache.erase(it) : std::next(it);
	}
	if (!id.empty()) {
		m_cache[key] = Cached{v, id};
	}
	auto& mine = Mine();
	dropped    = std::move(mine.prepared);
	mine.prepared = std::move(v);
	return true;
}

bool Registry::SwapPrepared()
{
	std::vector<Retired> released; // destroyed after the lock, so an unmap never runs under it
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		auto* mine = const_cast<ThreadPins*>(MineIfAny());
		if (!mine || !mine->prepared) {
			return false;
		}
		const auto now = std::chrono::steady_clock::now();
		// Release what was retired by earlier swaps first, so the version this swap retires survives it.
		auto keep_end = std::stable_partition(m_retired.begin(), m_retired.end(), [&](const Retired& r) {
			return now - r.at < m_retire_keep;
		});
		std::move(keep_end, m_retired.end(), std::back_inserter(released));
		m_retired.erase(keep_end, m_retired.end());

		const Version* swapped_out = mine->current.get();
		if (mine->current) {
			m_retired.push_back({std::move(mine->current), now});
		}
		mine->current = std::move(mine->prepared);
		mine->prepared.reset();
		// The process fallback moves on. The version it named may have no other owner left (its thread ended and
		// its retire keep ran out while it stayed the fallback), and a thread that never swapped may still hold a
		// reference from Now() to it. So it is retired now and gets the full retire keep: never unmapped here,
		// under the lock. (When it is this thread's own swapped-out version, that is retired above already.)
		if (m_latest && m_latest != mine->current && m_latest.get() != swapped_out) {
			m_retired.push_back({std::move(m_latest), now});
		}
		m_latest = mine->current;
		if (m_sets_now) {
			t_now = mine->current.get();
			g_now.store(m_latest.get(), std::memory_order_release);
		}
	}
	return true;
}

void Registry::ReleaseRetired()
{
	std::vector<Retired> released;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		const auto now      = std::chrono::steady_clock::now();
		auto       keep_end = std::stable_partition(m_retired.begin(), m_retired.end(), [&](const Retired& r) {
			return now - r.at < m_retire_keep;
		});
		std::move(keep_end, m_retired.end(), std::back_inserter(released));
		m_retired.erase(keep_end, m_retired.end());
	}
}

void Registry::SetRetireKeep(std::chrono::milliseconds keep)
{
	std::lock_guard<std::mutex> lock(m_mutex);
	m_retire_keep = keep;
}

size_t Registry::RetiredCount() const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	return m_retired.size();
}

void Registry::DropPrepared()
{
	Pin dropped;
	std::lock_guard<std::mutex> lock(m_mutex);
	if (auto* mine = const_cast<ThreadPins*>(MineIfAny())) {
		dropped = std::move(mine->prepared);
		mine->prepared.reset();
	}
}

bool Registry::HasPrepared() const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	const auto* mine = MineIfAny();
	return mine && mine->prepared != nullptr;
}

Pin Registry::Current() const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	const auto* mine = MineIfAny();
	return mine && mine->current ? mine->current : m_latest;
}

Pin Registry::Prepared() const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	const auto* mine = MineIfAny();
	return mine ? mine->prepared : nullptr;
}

void Registry::ForgetThread()
{
	ThreadPins gone; // released after the lock
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		auto it = m_threads.find(std::this_thread::get_id());
		if (it == m_threads.end()) {
			return;
		}
		gone = std::move(it->second);
		m_threads.erase(it);
		if (gone.current) {
			// kept for the retire keep, like a swapped-out version: a pointer taken from Now() may still be in use
			m_retired.push_back({std::move(gone.current), std::chrono::steady_clock::now()});
		}
		if (m_sets_now) {
			t_now = nullptr;
		}
		if (t_exit.registry == this) {
			t_exit.registry = nullptr;
		}
	}
}

size_t Registry::ThreadCount() const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	return m_threads.size();
}

size_t Registry::CachedCount() const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	size_t n = 0;
	for (const auto& [k, c] : m_cache) {
		n += c.version.expired() ? 0 : 1;
	}
	return n;
}

const Version& Now()
{
	static const Version* kEmpty = new Version(); // never destroyed, like the instance registry
	if (t_now) {
		return *t_now;
	}
	const Version* v = g_now.load(std::memory_order_acquire);
	return v ? *v : *kEmpty;
}

} // namespace hs::content
