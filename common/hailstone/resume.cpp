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
#include "common/hailstone/resume.h"

#include "fmt/format.h"
#include "sodium.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <system_error>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace hs::resume {

namespace {

static_assert(crypto_auth_hmacsha256_BYTES == 32);
static_assert(crypto_auth_hmacsha256_KEYBYTES == 32);

bool SodiumReady()
{
	static const bool ok = sodium_init() >= 0;
	return ok;
}

template <typename T>
std::vector<uint8> Bytes(const T& v)
{
	std::vector<uint8> out(sizeof(T));
	std::memcpy(out.data(), &v, sizeof(T));
	return out;
}

void SetHeader(HailstoneResumeHeader& h, uint32 magic, uint16 kind)
{
	h.magic  = magic;
	h.format = HAILSTONE_RESUME_FORMAT;
	h.kind   = kind;
}

bool HeaderIs(const uint8* data, size_t size, uint32 magic, uint16 kind)
{
	if (!data || size < sizeof(HailstoneResumeHeader)) {
		return false;
	}
	HailstoneResumeHeader h{};
	std::memcpy(&h, data, sizeof(h));
	return h.magic == magic && h.format == HAILSTONE_RESUME_FORMAT && h.kind == kind;
}

template <typename T>
std::optional<T> DecodeFixed(const uint8* data, size_t size, uint32 magic, uint16 kind)
{
	if (size < sizeof(T) || !HeaderIs(data, size, magic, kind)) {
		return std::nullopt;
	}
	T out{};
	std::memcpy(&out, data, sizeof(T));
	return out;
}

void AppendTarget(std::vector<uint8>& out, const Target& t)
{
	HailstoneResumeTargetHead head{};
	head.role     = t.role;
	head.host_len = static_cast<uint8>(t.host.size());
	head.port     = t.port;
	const auto b  = Bytes(head);
	out.insert(out.end(), b.begin(), b.end());
	out.insert(out.end(), t.host.begin(), t.host.end());
}

// Reads one target at `pos`; advances it.
std::optional<Target> ReadTarget(const uint8* data, size_t size, size_t& pos)
{
	if (size < pos + sizeof(HailstoneResumeTargetHead)) {
		return std::nullopt;
	}
	HailstoneResumeTargetHead head{};
	std::memcpy(&head, data + pos, sizeof(head));
	pos += sizeof(head);
	if (size < pos + head.host_len) {
		return std::nullopt;
	}
	Target t;
	t.role = head.role;
	t.port = head.port;
	t.host.assign(reinterpret_cast<const char*>(data + pos), head.host_len);
	pos += head.host_len;
	if (!ValidTarget(t)) {
		return std::nullopt;
	}
	return t;
}

template <typename Fields>
std::vector<uint8> EncodeWithTargets(Fields fields, uint16 kind, const std::vector<Target>& targets)
{
	if (targets.empty() || targets.size() > HAILSTONE_RESUME_TARGETS_MAX) {
		return {};
	}
	for (const auto& t : targets) {
		if (!ValidTarget(t)) {
			return {};
		}
	}
	SetHeader(fields.header, HAILSTONE_RESUME_MAGIC, kind);
	fields.target_count = static_cast<uint8>(targets.size());
	auto out = Bytes(fields);
	for (const auto& t : targets) {
		AppendTarget(out, t);
	}
	return out;
}

template <typename Fields>
std::optional<std::pair<Fields, std::vector<Target>>> DecodeWithTargets(const uint8* data, size_t size, uint16 kind)
{
	auto fields = DecodeFixed<Fields>(data, size, HAILSTONE_RESUME_MAGIC, kind);
	if (!fields || fields->target_count == 0 || fields->target_count > HAILSTONE_RESUME_TARGETS_MAX) {
		return std::nullopt;
	}
	std::vector<Target> targets;
	size_t              pos = sizeof(Fields);
	for (uint8 i = 0; i < fields->target_count; ++i) {
		auto t = ReadTarget(data, size, pos);
		if (!t) {
			return std::nullopt;
		}
		targets.push_back(std::move(*t));
	}
	return std::make_pair(*fields, std::move(targets));
}

int HexDigit(char c)
{
	if (c >= '0' && c <= '9') {
		return c - '0';
	}
	if (c >= 'a' && c <= 'f') {
		return c - 'a' + 10;
	}
	if (c >= 'A' && c <= 'F') {
		return c - 'A' + 10;
	}
	return -1;
}

bool ParseKeyLine(std::istringstream& in, Key& key, std::string& error)
{
	long long   id = -1, created = -1;
	std::string hex, extra;
	if (!(in >> id >> created >> hex) || (in >> extra)) {
		error = "a key line is `<name> <id> <created> <64 hex digits>`";
		return false;
	}
	if (id < 1 || id > 255) {
		error = fmt::format("key id {} is not 1-255", id);
		return false;
	}
	if (created < 0 || created > 0xffffffffll) {
		error = "a key's creation time is not unix seconds";
		return false;
	}
	if (hex.size() != 64) {
		error = "a key is 64 hex digits";
		return false;
	}
	for (size_t i = 0; i < 32; ++i) {
		const int hi = HexDigit(hex[2 * i]), lo = HexDigit(hex[2 * i + 1]);
		if (hi < 0 || lo < 0) {
			error = "a key is 64 hex digits";
			return false;
		}
		key.bytes[i] = static_cast<uint8>(hi * 16 + lo);
	}
	key.id      = static_cast<uint8>(id);
	key.created = static_cast<uint32>(created);
	return true;
}

Key NewKey(uint8 id, uint32 now)
{
	Key k;
	k.id      = id;
	k.created = now;
	SodiumReady();
	randombytes_buf(k.bytes.data(), k.bytes.size());
	return k;
}

void Mac(const HailstoneResumeToken& token, const Key& key, uint8* out)
{
	SodiumReady();
	crypto_auth_hmacsha256(out, reinterpret_cast<const uint8*>(&token), HAILSTONE_RESUME_TOKEN_SIGNED, key.bytes.data());
}

} // namespace

uint64 NewSessionId()
{
	SodiumReady();
	uint64 id = 0;
	while (id == 0) {
		randombytes_buf(&id, sizeof(id));
	}
	return id;
}

SessionDecision DecideSession(
	bool is_zoning, uint64 kept_session, uint32 kept_character, uint32 character_id, uint64 (*draw)()
)
{
	SessionDecision d;
	if (is_zoning && kept_session != 0 && character_id != 0 && kept_character == character_id) {
		d.session = kept_session;
		d.kept    = true;
		d.how     = "kept";
		return d;
	}
	d.session = draw();
	d.store   = true;
	if (is_zoning) {
		d.how = kept_session == 0 ? "new (zoning, none kept)" : "new (zoning, another character's kept)";
	}
	return d;
}

bool ValidTarget(const Target& t)
{
	return (t.role == HAILSTONE_RESUME_ROLE_OWNER || t.role == HAILSTONE_RESUME_ROLE_BACKUP) && !t.host.empty() &&
		t.host.size() <= HAILSTONE_RESUME_HOST_MAX && t.host.find('\0') == std::string::npos;
}

std::vector<uint8> EncodeOffer(const HailstoneResumeOffer& fields, const std::vector<Target>& targets)
{
	return EncodeWithTargets(fields, HAILSTONE_RESUME_KIND_OFFER, targets);
}

std::vector<uint8> EncodeMove(const HailstoneResumeMove& fields, const std::vector<Target>& targets)
{
	return EncodeWithTargets(fields, HAILSTONE_RESUME_KIND_MOVE, targets);
}

std::vector<uint8> EncodeAccepted(const HailstoneResumeAccepted& fields)
{
	auto f = fields;
	SetHeader(f.header, HAILSTONE_RESUME_MAGIC, HAILSTONE_RESUME_KIND_ACCEPTED);
	return Bytes(f);
}

std::vector<uint8> EncodeRefused(const HailstoneResumeRefused& fields, const std::optional<Target>& target)
{
	if (target && !ValidTarget(*target)) {
		return {};
	}
	auto f = fields;
	SetHeader(f.header, HAILSTONE_RESUME_MAGIC, HAILSTONE_RESUME_KIND_REFUSED);
	f.has_target = target ? 1 : 0;
	auto out     = Bytes(f);
	if (target) {
		AppendTarget(out, *target);
	}
	return out;
}

std::vector<uint8> EncodeResyncBegin(const HailstoneResumeResyncBegin& fields)
{
	auto f = fields;
	SetHeader(f.header, HAILSTONE_RESUME_MAGIC, HAILSTONE_RESUME_KIND_RESYNC_BEGIN);
	return Bytes(f);
}

std::vector<uint8> EncodeResyncEnd(const HailstoneResumeResyncEnd& fields)
{
	auto f = fields;
	SetHeader(f.header, HAILSTONE_RESUME_MAGIC, HAILSTONE_RESUME_KIND_RESYNC_END);
	return Bytes(f);
}

std::vector<uint8> EncodeHello(const HailstoneResumeHello& fields)
{
	auto f = fields;
	SetHeader(f.header, HAILSTONE_RESUME_REQUEST_MAGIC, HAILSTONE_RESUME_REQUEST_HELLO);
	return Bytes(f);
}

std::vector<uint8> EncodeFence(const HailstoneResumeFence& fields)
{
	auto f = fields;
	SetHeader(f.header, HAILSTONE_RESUME_REQUEST_MAGIC, HAILSTONE_RESUME_REQUEST_FENCE);
	return Bytes(f);
}

std::vector<uint8> EncodeResyncRequest(const HailstoneResumeResyncRequest& fields)
{
	auto f = fields;
	SetHeader(f.header, HAILSTONE_RESUME_REQUEST_MAGIC, HAILSTONE_RESUME_REQUEST_RESYNC);
	return Bytes(f);
}

std::optional<Offer> DecodeOffer(const uint8* data, size_t size)
{
	auto d = DecodeWithTargets<HailstoneResumeOffer>(data, size, HAILSTONE_RESUME_KIND_OFFER);
	if (!d) {
		return std::nullopt;
	}
	return Offer{d->first, std::move(d->second)};
}

std::optional<Move> DecodeMove(const uint8* data, size_t size)
{
	auto d = DecodeWithTargets<HailstoneResumeMove>(data, size, HAILSTONE_RESUME_KIND_MOVE);
	if (!d) {
		return std::nullopt;
	}
	return Move{d->first, std::move(d->second)};
}

std::optional<HailstoneResumeAccepted> DecodeAccepted(const uint8* data, size_t size)
{
	return DecodeFixed<HailstoneResumeAccepted>(data, size, HAILSTONE_RESUME_MAGIC, HAILSTONE_RESUME_KIND_ACCEPTED);
}

std::optional<Refused> DecodeRefused(const uint8* data, size_t size)
{
	auto f = DecodeFixed<HailstoneResumeRefused>(data, size, HAILSTONE_RESUME_MAGIC, HAILSTONE_RESUME_KIND_REFUSED);
	if (!f || f->has_target > 1) {
		return std::nullopt;
	}
	Refused out{*f, std::nullopt};
	if (f->has_target) {
		size_t pos = sizeof(HailstoneResumeRefused);
		out.target = ReadTarget(data, size, pos);
		if (!out.target) {
			return std::nullopt;
		}
	}
	return out;
}

std::optional<HailstoneResumeResyncBegin> DecodeResyncBegin(const uint8* data, size_t size)
{
	return DecodeFixed<HailstoneResumeResyncBegin>(data, size, HAILSTONE_RESUME_MAGIC, HAILSTONE_RESUME_KIND_RESYNC_BEGIN);
}

std::optional<HailstoneResumeResyncEnd> DecodeResyncEnd(const uint8* data, size_t size)
{
	return DecodeFixed<HailstoneResumeResyncEnd>(data, size, HAILSTONE_RESUME_MAGIC, HAILSTONE_RESUME_KIND_RESYNC_END);
}

std::optional<HailstoneResumeHello> DecodeHello(const uint8* data, size_t size)
{
	if (size != sizeof(HailstoneResumeHello)) {
		return std::nullopt;
	}
	return DecodeFixed<HailstoneResumeHello>(data, size, HAILSTONE_RESUME_REQUEST_MAGIC, HAILSTONE_RESUME_REQUEST_HELLO);
}

std::optional<HailstoneResumeFence> DecodeFence(const uint8* data, size_t size)
{
	return DecodeFixed<HailstoneResumeFence>(data, size, HAILSTONE_RESUME_REQUEST_MAGIC, HAILSTONE_RESUME_REQUEST_FENCE);
}

std::optional<HailstoneResumeResyncRequest> DecodeResyncRequest(const uint8* data, size_t size)
{
	return DecodeFixed<HailstoneResumeResyncRequest>(
		data, size, HAILSTONE_RESUME_REQUEST_MAGIC, HAILSTONE_RESUME_REQUEST_RESYNC
	);
}

RequestClass ClassifyRequest(const uint8* data, size_t size)
{
	if (!data || size < sizeof(HailstoneResumeHeader)) {
		return RequestClass::NotOurs;
	}
	HailstoneResumeHeader h{};
	std::memcpy(&h, data, sizeof(h));
	if (h.magic != HAILSTONE_RESUME_REQUEST_MAGIC) {
		return RequestClass::NotOurs;
	}
	// A hello comes on a new stream from a sender nobody knows yet: anything but format 1 at exactly 136 bytes is
	// not a client of ours and gets no answer (5.4 step 1). Reason 8 (section 4) is for a fence or resync request
	// of another format or an unknown kind, which arrive on an established client stream.
	if (h.kind == HAILSTONE_RESUME_REQUEST_HELLO) {
		return h.format == HAILSTONE_RESUME_FORMAT && size == sizeof(HailstoneResumeHello) ? RequestClass::Hello
																							: RequestClass::NotOurs;
	}
	if (h.format != HAILSTONE_RESUME_FORMAT) {
		return RequestClass::Unknown;
	}
	switch (h.kind) {
		case HAILSTONE_RESUME_REQUEST_FENCE:
			return size >= sizeof(HailstoneResumeFence) ? RequestClass::Fence : RequestClass::NotOurs;
		case HAILSTONE_RESUME_REQUEST_RESYNC:
			return size >= sizeof(HailstoneResumeResyncRequest) ? RequestClass::ResyncRequest : RequestClass::NotOurs;
		default:
			return RequestClass::Unknown;
	}
}

uint32 SpawnIdHash(std::vector<uint32> ids)
{
	std::sort(ids.begin(), ids.end());
	uint32 h = 2166136261u;
	for (uint32 id : ids) {
		for (int i = 0; i < 4; ++i) {
			h ^= static_cast<uint8>(id >> (8 * i));
			h *= 16777619u;
		}
	}
	return h;
}

// --- keys ---

const Key* KeyRing::Find(uint8 id) const
{
	if (id == 0) {
		return nullptr;
	}
	if (current && current->id == id) {
		return &*current;
	}
	if (previous && previous->id == id) {
		return &*previous;
	}
	return nullptr;
}

std::string FormatKeyRing(const KeyRing& ring)
{
	auto line = [](const char* name, const Key& k) {
		std::string hex;
		for (uint8 b : k.bytes) {
			hex += fmt::format("{:02x}", b);
		}
		return fmt::format("{} {} {} {}\n", name, k.id, k.created, hex);
	};
	std::string out =
		"# Hailstorm resume keys (docs/server/client-resume.md 5.3). Written by hs-control; keep it secret.\n"
		"format 1\n";
	if (ring.current) {
		out += line("current", *ring.current);
	}
	if (ring.previous) {
		out += line("previous", *ring.previous);
	}
	return out;
}

bool ParseKeyRing(std::string_view text, KeyRing& ring, std::string& error)
{
	KeyRing out;
	bool    format_seen = false;
	std::istringstream lines{std::string(text)};
	std::string        line;
	int                number = 0;
	while (std::getline(lines, line)) {
		++number;
		if (!line.empty() && line.back() == '\r') {
			line.pop_back();
		}
		const auto first = line.find_first_not_of(" \t");
		if (first == std::string::npos || line[first] == '#') {
			continue;
		}
		std::istringstream in(line);
		std::string        name;
		in >> name;
		if (name == "format") {
			int         format = 0;
			std::string extra;
			if (!(in >> format) || (in >> extra) || format != 1 || format_seen) {
				error = fmt::format("line {}: the format must be 1, once", number);
				return false;
			}
			format_seen = true;
			continue;
		}
		if (name != "current" && name != "previous") {
			error = fmt::format("line {}: unknown entry [{}]", number, name);
			return false;
		}
		auto& slot = name == "current" ? out.current : out.previous;
		if (slot) {
			error = fmt::format("line {}: a second {} key", number, name);
			return false;
		}
		Key k;
		if (!ParseKeyLine(in, k, error)) {
			error = fmt::format("line {}: {}", number, error);
			return false;
		}
		slot = k;
	}
	if (!format_seen) {
		error = "no `format 1` line";
		return false;
	}
	if (!out.current) {
		error = "no current key";
		return false;
	}
	if (out.previous && out.previous->id == out.current->id) {
		error = "the previous key has the current key's id";
		return false;
	}
	ring = out;
	return true;
}

KeyRing Rotated(const KeyRing& ring, uint32 now)
{
	KeyRing out;
	uint8   id = 1;
	if (ring.current) {
		id = ring.current->id >= 255 ? 1 : static_cast<uint8>(ring.current->id + 1);
	}
	out.previous = ring.current;
	out.current  = NewKey(id, now);
	return out;
}

bool RotationDue(const KeyRing& ring, uint32 now, uint32 max_age)
{
	if (!ring.current) {
		return true;
	}
	return now >= ring.current->created && now - ring.current->created >= max_age;
}

std::string KeyFileBeside(const std::string& secret_key_file)
{
	return (std::filesystem::path(secret_key_file).parent_path() / "resume.key").string();
}

bool LoadKeyRing(const std::string& path, KeyRing& ring, std::string& error, bool* missing)
{
	namespace fs = std::filesystem;
	std::error_code ec;
	if (missing) {
		*missing = false;
	}
	if (!fs::exists(path, ec)) {
		if (missing) {
			*missing = true;
		}
		error = fmt::format("{} does not exist", path);
		return false;
	}
	std::ifstream in(path, std::ios::binary);
	if (!in) {
		error = fmt::format("cannot read {}", path);
		return false;
	}
	std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	if (text.size() > 4096) {
		error = fmt::format("{} is larger than a resume key file", path);
		return false;
	}
	std::string why;
	if (!ParseKeyRing(text, ring, why)) {
		error = fmt::format("{}: {}", path, why);
		return false;
	}
	return true;
}

bool SaveKeyRing(const std::string& path, const KeyRing& ring, std::string& error)
{
	namespace fs = std::filesystem;
	if (!ring.current) {
		error = "a resume key ring needs a current key";
		return false;
	}
	std::error_code ec;
	const auto      parent = fs::path(path).parent_path();
	if (!parent.empty()) {
		fs::create_directories(parent, ec);
	}
	const auto text = FormatKeyRing(ring);
	const auto tmp  = path + ".tmp";
	fs::remove(tmp, ec);
#ifndef _WIN32
	const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
	if (fd < 0) {
		error = fmt::format("cannot create {}", tmp);
		return false;
	}
	const bool written = ::write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size()) && ::fsync(fd) == 0;
	::close(fd);
#else
	std::ofstream out(tmp, std::ios::binary);
	out.write(text.data(), static_cast<std::streamsize>(text.size()));
	out.close();
	const bool written = static_cast<bool>(out);
#endif
	if (!written) {
		fs::remove(tmp, ec);
		error = fmt::format("cannot write {}", tmp);
		return false;
	}
	fs::rename(tmp, path, ec);
	if (ec) {
		fs::remove(tmp, ec);
		error = fmt::format("cannot rename {} to {}", tmp, path);
		return false;
	}
	return true;
}

bool LoadOrCreateKeyRing(const std::string& path, uint32 now, KeyRing& ring, std::string& error, bool* created)
{
	if (created) {
		*created = false;
	}
	bool missing = false;
	if (LoadKeyRing(path, ring, error, &missing)) {
		return true;
	}
	if (!missing) {
		return false; // a broken file is never overwritten: fix or remove it by hand
	}
	const auto fresh = Rotated(KeyRing{}, now);
	if (!SaveKeyRing(path, fresh, error)) {
		return false;
	}
	ring = fresh;
	if (created) {
		*created = true;
	}
	return true;
}

bool KeyRingFile::Refresh(std::string* error)
{
	// The file's identity: its modification time, size and (POSIX) inode. A rotation renames a new file into place,
	// so the inode changes even when the time and size do not.
	long long stamp = 0, size = 0, inode = 0;
#ifndef _WIN32
	struct stat st {};
	if (::stat(m_path.c_str(), &st) != 0) {
		if (error) {
			*error = fmt::format("{} cannot be read", m_path);
		}
		return m_ring.current.has_value();
	}
	stamp = static_cast<long long>(st.st_mtim.tv_sec) * 1000000000LL + st.st_mtim.tv_nsec;
	size  = static_cast<long long>(st.st_size);
	inode = static_cast<long long>(st.st_ino);
#else
	namespace fs = std::filesystem;
	std::error_code ec;
	const auto      mtime = fs::last_write_time(m_path, ec);
	if (ec) {
		if (error) {
			*error = fmt::format("{} cannot be read", m_path);
		}
		return m_ring.current.has_value();
	}
	size  = static_cast<long long>(fs::file_size(m_path, ec));
	stamp = static_cast<long long>(mtime.time_since_epoch().count());
#endif
	if (stamp == m_mtime && size == m_size && inode == m_inode) {
		return m_ring.current.has_value();
	}
	KeyRing     ring;
	std::string why;
	if (!LoadKeyRing(m_path, ring, why)) {
		if (error) {
			*error = why;
		}
		return m_ring.current.has_value();
	}
	m_ring  = ring;
	m_mtime = stamp;
	m_size  = size;
	m_inode = inode;
	return true;
}

// --- the token ---

void SignToken(HailstoneResumeToken& token, const Key& key)
{
	token.magic  = HAILSTONE_RESUME_TOKEN_MAGIC;
	token.format = HAILSTONE_RESUME_TOKEN_FORMAT;
	token.key_id = key.id;
	Mac(token, key, token.mac);
}

bool IssueToken(HailstoneResumeToken& token, const KeyRing& ring, uint32 now, uint32 lifetime_s)
{
	if (!ring.current) {
		return false;
	}
	token.issued_at  = now;
	token.expires_at = now + lifetime_s;
	SignToken(token, *ring.current);
	return true;
}

TokenStatus VerifyToken(const uint8* bytes, size_t size, const KeyRing& ring, uint32 now, HailstoneResumeToken* out)
{
	if (!bytes || size != sizeof(HailstoneResumeToken)) {
		return TokenStatus::BadSize;
	}
	HailstoneResumeToken t{};
	std::memcpy(&t, bytes, sizeof(t));
	if (t.magic != HAILSTONE_RESUME_TOKEN_MAGIC) {
		return TokenStatus::BadMagic;
	}
	if (t.format != HAILSTONE_RESUME_TOKEN_FORMAT) {
		return TokenStatus::BadFormat;
	}
	const Key* key = ring.Find(t.key_id);
	if (!key) {
		return TokenStatus::UnknownKey;
	}
	SodiumReady();
	if (crypto_auth_hmacsha256_verify(t.mac, bytes, HAILSTONE_RESUME_TOKEN_SIGNED, key->bytes.data()) != 0) {
		return TokenStatus::BadMac;
	}
	// Only a token whose MAC checked out is handed back: its fields are ours, not the sender's (a per-character
	// limit or a log keyed on an unverified character_id would let a forger act against another player).
	if (out) {
		*out = t;
	}
	if (now > t.expires_at) {
		return TokenStatus::Expired;
	}
	return TokenStatus::Ok;
}

uint16 RefusalFor(TokenStatus status)
{
	switch (status) {
		case TokenStatus::Ok:
			return 0;
		case TokenStatus::Expired:
			return HAILSTONE_RESUME_REFUSED_EXPIRED;
		default:
			return HAILSTONE_RESUME_REFUSED_BAD_TOKEN;
	}
}

const char* TokenStatusName(TokenStatus status)
{
	switch (status) {
		case TokenStatus::Ok: return "ok";
		case TokenStatus::BadSize: return "bad size";
		case TokenStatus::BadMagic: return "bad magic";
		case TokenStatus::BadFormat: return "bad format";
		case TokenStatus::UnknownKey: return "unknown key";
		case TokenStatus::BadMac: return "bad signature";
		case TokenStatus::Expired: return "expired";
	}
	return "unknown";
}

} // namespace hs::resume
