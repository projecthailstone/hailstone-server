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
#include "common/content_feed.h"

#include "common/compression.h"
#include "common/database/engine_ddl.h"
#include "common/content_apply.h"
#include "common/content_domains.h"
#include "common/database.h"
#include "common/eqemu_logsys.h"
#include "common/repositories/base_data_repository.h"
#include "common/repositories/spells_new_repository.h"
#include "common/strings.h"

#include "fmt/format.h"
#include "zlib.h"

#include <algorithm>
#include <charconv>
#include <cstring>
#include <random>
#include <set>

namespace hs::content {

namespace {

void Put16(std::string& out, uint16 v)
{
	out.push_back(static_cast<char>(v & 0xff));
	out.push_back(static_cast<char>(v >> 8));
}

void Put32(std::string& out, uint32 v)
{
	for (int i = 0; i < 4; ++i) {
		out.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
	}
}

void Put64(std::string& out, uint64 v)
{
	for (int i = 0; i < 8; ++i) {
		out.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
	}
}

// A whole decimal number, nothing else ("12", "-3"); false for "", "1a", " 1", "+1".
bool Number(std::string_view s, int64& out)
{
	if (s.empty()) {
		return false;
	}
	auto r = std::from_chars(s.data(), s.data() + s.size(), out);
	return r.ec == std::errc() && r.ptr == s.data() + s.size();
}

// "a:b" as two numbers.
bool NumberPair(std::string_view key, int64& a, int64& b)
{
	const auto colon = key.find(':');
	return colon != std::string_view::npos && Number(key.substr(0, colon), a) && Number(key.substr(colon + 1), b);
}

bool HasLineEnd(std::string_view s)
{
	return s.find_first_of("\r\n") != std::string_view::npos;
}

// The n-th '^' field of a line (0-based); "" past the last.
std::string_view Field(std::string_view line, int n)
{
	size_t start = 0;
	for (int i = 0; i < n; ++i) {
		start = line.find('^', start);
		if (start == std::string_view::npos) {
			return {};
		}
		++start;
	}
	return line.substr(start, line.find('^', start) - start);
}

int FieldCount(std::string_view line)
{
	return static_cast<int>(std::count(line.begin(), line.end(), '^')) + 1;
}

std::string RowName(const Row& row)
{
	return fmt::format("{} [{}]", DomainName(row.domain), row.key);
}

// Whether a row goes in the transfer body from `from`: a fed row that changed after it, and no tombstone in a
// full body.
bool InBody(const RowKey& key, const Stored& row, uint32 from)
{
	return !ServerOnly(key.first) && row.version > from && !(from == 0 && row.deleted);
}

size_t BodySize(const State& state, uint32 from)
{
	size_t size = sizeof(HailstoneContentBodyHeader);
	for (const auto& [key, row] : state.rows) {
		if (InBody(key, row, from)) {
			size += 2 + 2 + key.second.size() + 4 + row.payload.size();
		}
	}
	return size;
}

} // namespace

uint64 Hash(std::string_view payload)
{
	uint64 h = 14695981039346656037ull;
	for (const unsigned char c : payload) {
		h ^= c;
		h *= 1099511628211ull;
	}
	return h;
}

uint64 RowHash(const Row& row)
{
	return row.hashed ? row.hash : Hash(row.payload);
}

Row HashedRow(uint8 domain, std::string key, uint64 hash)
{
	Row row;
	row.domain = domain;
	row.key    = std::move(key);
	row.hashed = true;
	row.hash   = hash;
	return row;
}

const char* DomainName(uint8 domain)
{
	switch (domain) {
	case kDomainStrings: return "string";
	case kDomainSpells: return "spell";
	case kDomainBaseData: return "base data";
	case kDomainSkillCaps: return "skill cap";
	case kDomainZones: return "zone";
	case kDomainPolicy: return "policy";
	case kDomainKitCategories: return "kit category";
	case kDomainItems: return "item";
	case kDomainSpellServer: return "spell server data";
	case kDomainAaAbility: return "AA ability";
	case kDomainAaRank: return "AA rank";
	case kDomainAaRankEffect: return "AA rank effect";
	case kDomainAaRankPrereq: return "AA rank prerequisite";
	case kDomainQuests: return "quest";
	case kDomainKits: return "kit";
	case kDomainPolicyServer: return "server policy";
	}
	return "unknown";
}

Row StringRow(int64 type, int64 id, std::string_view text)
{
	return {HAILSTONE_CONTENT_DOMAIN_STRINGS, fmt::format("{}:{}", type, id), std::string(text)};
}

Row SpellRow(int64 id, std::string_view line)
{
	return {HAILSTONE_CONTENT_DOMAIN_SPELLS, std::to_string(id), std::string(line)};
}

Row BaseDataRow(int64 level, int64 class_id, std::string_view line)
{
	return {HAILSTONE_CONTENT_DOMAIN_BASE_DATA, fmt::format("{}:{}", level, class_id), std::string(line)};
}

Row ZoneRow(int64 zone_id, std::string_view short_name, std::string_view long_name, int64 expansion)
{
	return {HAILSTONE_CONTENT_DOMAIN_ZONES, std::to_string(zone_id), fmt::format("{}^{}^{}", short_name, long_name, expansion)};
}

std::string FileLine(const std::vector<const char*>& fields)
{
	std::string line;
	for (size_t i = 0; i < fields.size(); ++i) {
		if (i) {
			line.push_back('^');
		}
		if (fields[i]) {
			line.append(fields[i]);
		}
	}
	return line;
}

bool SkillCapRows(const std::vector<SkillCap>& caps, Rows& out, std::string& error)
{
	std::map<std::pair<int64, int64>, std::vector<uint16>> by_key; // (class, skill) -> cap per level
	std::set<std::string> seen_levels;
	for (const auto& c : caps) {
		if (c.class_id < 0 || c.skill_id < 0) {
			error = fmt::format("skill cap class [{}] skill [{}]: a negative class or skill", c.class_id, c.skill_id);
			return false;
		}
		if (c.level < 0) {
			error = fmt::format("skill cap [{}:{}]: level [{}] is negative", c.class_id, c.skill_id, c.level);
			return false;
		}
		if (c.cap < 0 || c.cap > 0xffff) {
			error = fmt::format(
				"skill cap [{}:{}] level [{}]: cap [{}] is outside 0 to 65535",
				c.class_id,
				c.skill_id,
				c.level,
				c.cap
			);
			return false;
		}
		if (!seen_levels.insert(fmt::format("{}:{}:{}", c.class_id, c.skill_id, c.level)).second) {
			error = fmt::format("skill cap [{}:{}] level [{}]: duplicate", c.class_id, c.skill_id, c.level);
			return false;
		}
		auto& levels = by_key[{c.class_id, c.skill_id}];
		if (c.level > kMaxLevel) {
			continue; // the client's table ends at kMaxLevel
		}
		if (levels.size() <= static_cast<size_t>(c.level)) {
			levels.resize(c.level + 1, 0);
		}
		levels[c.level] = static_cast<uint16>(c.cap);
	}

	for (const auto& [key, levels] : by_key) {
		if (levels.empty()) {
			continue; // only levels the client does not keep
		}
		Row row;
		row.domain = HAILSTONE_CONTENT_DOMAIN_SKILL_CAPS;
		row.key    = fmt::format("{}:{}", key.first, key.second);
		Put16(row.payload, static_cast<uint16>(levels.size()));
		for (const auto cap : levels) {
			Put16(row.payload, cap);
		}
		out.push_back(std::move(row));
	}
	return true;
}

bool Validate(const Row& row, std::string& error)
{
	if (row.key.empty() || row.key.size() > kMaxKeyLength) {
		error = fmt::format("{}: the key must have 1 to {} bytes", RowName(row), kMaxKeyLength);
		return false;
	}
	if (row.hashed) {
		// a hashed row has no payload to check; a fed row must carry the payload clients get
		if (!ServerOnly(row.domain)) {
			error = fmt::format("{}: a fed row carries its payload, not only a hash", RowName(row));
			return false;
		}
		if (!row.payload.empty()) {
			error = fmt::format("{}: a hashed row has no payload", RowName(row));
			return false;
		}
		if (!KnownDomain(row.domain)) {
			error = fmt::format("{}: domain {} is not one the feed carries", RowName(row), row.domain);
			return false;
		}
		return true;
	}
	if (row.payload.size() > HAILSTONE_CONTENT_MAX_PAYLOAD) {
		error = fmt::format(
			"{}: the payload has {} bytes, more than {}",
			RowName(row),
			row.payload.size(),
			HAILSTONE_CONTENT_MAX_PAYLOAD
		);
		return false;
	}

	// A fed key goes on the wire, and a Hailstone client drops a whole body holding a key that is not ASCII digits
	// and ':' (content-feed.md). A server-only key never leaves the server, so it may be any text (a quest name).
	if (KnownDomain(row.domain) && !ServerOnly(row.domain) &&
		!std::all_of(row.key.begin(), row.key.end(), [](char c) { return (c >= '0' && c <= '9') || c == ':'; })) {
		error = fmt::format("{}: a fed key is ASCII digits and ':'", RowName(row));
		return false;
	}

	int64 a = 0;
	int64 b = 0;
	switch (row.domain) {
	case HAILSTONE_CONTENT_DOMAIN_STRINGS: {
		// any text: a fed string never passes through a dbstr_us.txt line
		if (!NumberPair(row.key, a, b)) {
			error = fmt::format("{}: the key is not <type>:<id>", RowName(row));
			return false;
		}
		return true;
	}
	case HAILSTONE_CONTENT_DOMAIN_SPELLS: {
		if (!Number(row.key, a) || a < 1 || a > HAILSTONE_CONTENT_MAX_SPELL_ID) {
			error = fmt::format("{}: a spell id is 1 to {}", RowName(row), HAILSTONE_CONTENT_MAX_SPELL_ID);
			return false;
		}
		if (HasLineEnd(row.payload)) {
			error = fmt::format("{}: a text field holds a line end", RowName(row));
			return false;
		}
		if (FieldCount(row.payload) != kSpellLineFields) {
			error = fmt::format(
				"{}: the line has {} fields, not {} (a text field holding '^'?)",
				RowName(row),
				FieldCount(row.payload),
				kSpellLineFields
			);
			return false;
		}
		if (Field(row.payload, 0) != row.key) {
			error = fmt::format("{}: the line's first field is not the id", RowName(row));
			return false;
		}
		return true;
	}
	case HAILSTONE_CONTENT_DOMAIN_BASE_DATA: {
		if (!NumberPair(row.key, a, b) || a < 1 || a > kMaxLevel || b < 1 || b > kMaxClass) {
			error = fmt::format("{}: a level is 1 to {} and a class 1 to {}", RowName(row), kMaxLevel, kMaxClass);
			return false;
		}
		if (HasLineEnd(row.payload) || FieldCount(row.payload) != kBaseDataFields) {
			error = fmt::format("{}: the line does not have {} fields on one line", RowName(row), kBaseDataFields);
			return false;
		}
		if (fmt::format("{}:{}", Field(row.payload, 0), Field(row.payload, 1)) != row.key) {
			error = fmt::format("{}: the line's level and class are not the key's", RowName(row));
			return false;
		}
		return true;
	}
	case HAILSTONE_CONTENT_DOMAIN_SKILL_CAPS: {
		if (!NumberPair(row.key, a, b) || a < 1 || a > kMaxClass || b < 0 || b > kMaxSkill) {
			error = fmt::format("{}: a class is 1 to {} and a skill 0 to {}", RowName(row), kMaxClass, kMaxSkill);
			return false;
		}
		const size_t count = row.payload.size() >= 2
			? static_cast<uint8>(row.payload[0]) | (static_cast<uint8>(row.payload[1]) << 8)
			: 0;
		if (count < 1 || count > kMaxLevel + 1 || row.payload.size() != 2 + 2 * count) {
			error = fmt::format("{}: the caps must cover levels 0 to at most {}", RowName(row), kMaxLevel);
			return false;
		}
		return true;
	}
	case HAILSTONE_CONTENT_DOMAIN_ZONES: {
		if (!Number(row.key, a) || a < 1) {
			error = fmt::format("{}: a zone id is 1 or more", RowName(row));
			return false;
		}
		if (HasLineEnd(row.payload) || FieldCount(row.payload) != 3) {
			error = fmt::format("{}: a name holds '^' or a line end", RowName(row));
			return false;
		}
		if (Field(row.payload, 0).empty()) {
			error = fmt::format("{}: the zone has no short name", RowName(row));
			return false;
		}
		if (!Number(Field(row.payload, 2), b)) {
			error = fmt::format("{}: the expansion is not a number", RowName(row));
			return false;
		}
		return true;
	}
	}

	if (KnownDomain(row.domain)) {
		return true; // judged by its DomainHandler's validate (common/content_domains.h)
	}

	error = fmt::format("{}: domain {} is not one the feed carries", RowName(row), row.domain);
	return false;
}

bool Validate(const Rows& rows, std::string& error)
{
	std::set<std::pair<uint8, std::string_view>> seen;
	size_t                                       body = sizeof(HailstoneContentBodyHeader);
	for (const auto& row : rows) {
		if (!Validate(row, error)) {
			return false;
		}
		if (!seen.emplace(row.domain, row.key).second) {
			error = fmt::format("{}: the row is there twice", RowName(row));
			return false;
		}
		if (!ServerOnly(row.domain)) {
			body += 2 + 2 + row.key.size() + 4 + row.payload.size();
		}
	}
	if (body > HAILSTONE_CONTENT_MAX_RAW) {
		error = fmt::format("the content is {} bytes, more than one transfer's {}", body, HAILSTONE_CONTENT_MAX_RAW);
		return false;
	}
	return true;
}

uint64 NewSetId()
{
	std::random_device rd;
	uint64             id = 0;
	while (id == 0) {
		id = (static_cast<uint64>(rd()) << 32) ^ rd();
	}
	return id;
}

std::vector<uint32> Changes::Ids(uint8 domain) const
{
	std::vector<uint32> ids;
	for (const auto& [d, key] : keys) {
		if (d == domain) {
			ids.push_back(Strings::ToUnsignedInt(key));
		}
	}
	return ids;
}

std::vector<uint32> Changes::SpellIds() const
{
	std::vector<uint32> ids;
	for (const auto& [domain, key] : keys) {
		if (domain == HAILSTONE_CONTENT_DOMAIN_SPELLS) {
			ids.push_back(Strings::ToUnsignedInt(key));
		}
	}
	return ids;
}

bool Plan(
	const State& journal,
	const Rows&  source,
	uint64       new_set_id,
	State&       next,
	Changes&     changes,
	std::string& error,
	bool         force_bump
)
{
	if (!Validate(source, error)) {
		return false;
	}

	const bool   first   = journal.set_id == 0 || journal.version == 0;
	const uint32 version = first ? 1 : journal.version + 1;

	State   out;
	Changes diff;
	diff.fresh = first;
	for (const auto& row : source) {
		Stored s;
		s.hash    = RowHash(row);
		s.payload = row.payload; // empty for a hashed row
		s.version = version;

		const auto old = first ? journal.rows.end() : journal.rows.find({row.domain, row.key});
		if (old != journal.rows.end() && !old->second.deleted && !old->second.resend && old->second.hash == s.hash) {
			s.version = old->second.version;
		}
		else {
			++(old != journal.rows.end() && !old->second.deleted ? diff.changed : diff.added);
			diff.keys.emplace_back(row.domain, row.key);
			diff.domains |= DomainBit(row.domain);
		}
		out.rows.emplace(RowKey{row.domain, row.key}, std::move(s));
	}

	if (!first) {
		for (const auto& [key, old] : journal.rows) {
			if (out.rows.count(key)) {
				continue;
			}
			Stored s;
			s.deleted = true;
			s.version = old.version;
			if (!old.deleted) {
				s.version = version;
				++diff.removed;
				diff.keys.push_back(key);
				diff.domains |= DomainBit(key.first);
			}
			out.rows.emplace(key, std::move(s));
		}
	}

	out.set_id  = first ? new_set_id : journal.set_id;
	out.version = first || force_bump || !diff.keys.empty() ? version : journal.version;

	next    = std::move(out);
	changes = std::move(diff);
	return true;
}

State Restore(const State& journal, const Rows& source, std::vector<RowKey>* withheld)
{
	State out;
	out.set_id  = journal.set_id;
	out.version = journal.version;

	for (const auto& [key, old] : journal.rows) {
		if (old.deleted) {
			Stored s;
			s.deleted = true;
			s.version = old.version;
			out.rows.emplace(key, std::move(s));
		}
	}
	for (const auto& row : source) {
		const auto old = journal.rows.find({row.domain, row.key});
		if (old == journal.rows.end() || old->second.deleted || old->second.resend ||
			old->second.hash != RowHash(row)) {
			continue;
		}
		Stored s;
		s.version = old->second.version;
		s.hash    = old->second.hash;
		s.payload = row.payload;
		out.rows.emplace(old->first, std::move(s));
	}
	if (withheld) {
		withheld->clear();
		for (const auto& [key, old] : journal.rows) {
			if (!old.deleted && !out.rows.count(key)) {
				withheld->push_back(key);
			}
		}
	}
	return out;
}

std::vector<RowKey> ResendKeys(const State& journal, const std::vector<RowKey>& withheld)
{
	std::vector<RowKey> out;
	for (const auto& key : withheld) {
		if (ServerOnly(key.first)) {
			continue; // no client holds it
		}
		const auto it = journal.rows.find(key);
		if (it == journal.rows.end() || !it->second.resend) {
			out.push_back(key);
		}
	}
	return out;
}

Bucket::Bucket(uint32 capacity, uint32 per_second)
	: m_capacity(capacity * 1000ull), m_per_second(per_second), m_have(capacity * 1000ull)
{
}

bool Bucket::Take(uint32 cost, uint64 now_ms)
{
	if (now_ms > m_last) {
		m_have = std::min(m_capacity, m_have + (now_ms - m_last) * m_per_second);
	}
	m_last = now_ms; // a clock that went back (it wrapped) earns nothing

	const uint64 price = cost * 1000ull;
	if (m_have < price) {
		return false;
	}
	m_have -= price;
	return true;
}

uint32 RequestGate::Cost(std::string_view request)
{
	if (request.size() != sizeof(HailstoneContentRequest)) {
		return 1;
	}
	HailstoneContentRequest r{};
	memcpy(&r, request.data(), sizeof(r));
	return std::clamp<uint32>(r.piece_count, 1, HAILSTONE_CONTENT_MAX_PIECES);
}

RequestGate::Verdict RequestGate::Offer(std::string_view request, uint64 now_ms)
{
	// only a request is worth keeping: anything else is answered with nothing, now or never
	if (request.size() != sizeof(HailstoneContentRequest)) {
		return m_pieces.Take(1, now_ms) ? Verdict::Now : Verdict::Dropped;
	}
	// behind the ones already waiting, so answers keep the order of the requests
	if (m_waiting.empty() && m_pieces.Take(Cost(request), now_ms)) {
		return Verdict::Now;
	}
	if (m_waiting.size() >= kGateWaiting) {
		return Verdict::Dropped;
	}
	m_waiting.emplace_back(request);
	return Verdict::Later;
}

bool RequestGate::Next(std::string& request, uint64 now_ms)
{
	if (m_waiting.empty() || !m_pieces.Take(Cost(m_waiting.front()), now_ms)) {
		return false;
	}
	request = std::move(m_waiting.front());
	m_waiting.pop_front();
	return true;
}

std::string BuildBody(const State& state, uint32 from)
{
	std::string body;
	body.reserve(BodySize(state, from));

	uint32 count = 0;
	for (const auto& [key, row] : state.rows) {
		count += InBody(key, row, from);
	}

	Put32(body, HAILSTONE_CONTENT_BODY_MAGIC);
	Put16(body, HAILSTONE_CONTENT_FORMAT);
	Put16(body, 0);
	Put64(body, state.set_id);
	Put32(body, from);
	Put32(body, state.version);
	Put32(body, count);

	// the store is ordered by domain, then key
	for (const auto& [key, row] : state.rows) {
		if (!InBody(key, row, from)) {
			continue;
		}
		body.push_back(static_cast<char>(key.first));
		body.push_back(static_cast<char>(row.deleted ? HAILSTONE_CONTENT_OP_DELETE : HAILSTONE_CONTENT_OP_UPSERT));
		Put16(body, static_cast<uint16>(key.second.size()));
		body.append(key.second);
		Put32(body, row.deleted ? 0 : static_cast<uint32>(row.payload.size()));
		if (!row.deleted) {
			body.append(row.payload);
		}
	}
	return body;
}

std::shared_ptr<const Transfer> BuildTransfer(const State& state, uint32 from, std::string* error)
{
	const auto body = BuildBody(state, from);
	if (body.size() > HAILSTONE_CONTENT_MAX_RAW) {
		if (error) {
			*error = fmt::format(
				"the transfer from [{}] to [{}] is [{}] bytes, too large to send",
				from,
				state.version,
				body.size()
			);
		}
		return nullptr;
	}

	auto t      = std::make_shared<Transfer>();
	t->from     = from;
	t->to       = state.version;
	t->raw_size = static_cast<uint32>(body.size());
	t->data.resize(compressBound(static_cast<uLong>(body.size())));
	const auto size = EQ::DeflateData(body.data(), t->raw_size, t->data.data(), static_cast<uint32>(t->data.size()));
	if (!size) {
		if (error) {
			*error = fmt::format("the transfer from [{}] to [{}] could not be compressed", from, state.version);
		}
		return nullptr;
	}
	t->data.resize(size);
	t->data.shrink_to_fit();
	return t;
}

uint32 Transfer::Pieces() const
{
	return static_cast<uint32>((data.size() + HAILSTONE_CONTENT_PIECE_SIZE - 1) / HAILSTONE_CONTENT_PIECE_SIZE);
}

Feed& Feed::Instance()
{
	static Feed feed;
	return feed;
}

std::string Feed::Header(uint16 kind, uint64 set, uint32 from, uint32 to)
{
	std::string out;
	out.reserve(sizeof(HailstoneContentHeader));
	Put32(out, HAILSTONE_CONTENT_MAGIC);
	Put16(out, HAILSTONE_CONTENT_FORMAT);
	Put16(out, kind);
	Put64(out, set);
	Put32(out, from);
	Put32(out, to);
	Put32(out, 0); // piece
	Put32(out, 0); // pieces
	Put32(out, 0); // total_size
	Put32(out, 0); // raw_size
	return out;
}

std::string Feed::Reset(uint64 set, uint32 to, uint32 tables)
{
	std::string out = Header(HAILSTONE_CONTENT_KIND_RESET, set, 0, to);
	Put32(out, tables);
	return out;
}

void Feed::SetState(State state)
{
	// A kept transfer is found by its versions. One cut from another set, or from other rows at the same version
	// (a Restore() state that an apply completes), must not be found again.
	if (state.set_id != m_state.set_id || state.version <= m_state.version) {
		m_transfers.clear();
	}

	m_state  = std::move(state);
	m_loaded = true;

	// only the versions of rows clients get: clients on either side of a version that changed only server-only
	// rows hold the same rows, and share a delta
	std::set<uint32> versions;
	for (const auto& [key, row] : m_state.rows) {
		if (!ServerOnly(key.first)) {
			versions.insert(row.version);
		}
	}
	m_versions.assign(versions.begin(), versions.end());
}

uint32 Feed::DeltaBase(uint32 have) const
{
	const auto above = std::upper_bound(m_versions.begin(), m_versions.end(), have);
	return above == m_versions.begin() ? 0 : *(above - 1);
}

std::shared_ptr<const Transfer> Feed::FindTransfer(uint32 from, uint32 to)
{
	for (size_t i = 0; i < m_transfers.size(); ++i) {
		if (m_transfers[i]->from == from && m_transfers[i]->to == to) {
			auto t = m_transfers[i];
			m_transfers.erase(m_transfers.begin() + i);
			m_transfers.insert(m_transfers.begin(), t);
			return t;
		}
	}
	return nullptr;
}

std::shared_ptr<const Transfer> Feed::FindTransferFor(uint32 have, uint32 to)
{
	std::shared_ptr<const Transfer> best;
	for (const auto& t : m_transfers) {
		if (t->to == to && t->from <= have && (!best || t->from > best->from)) {
			best = t;
		}
	}
	return best ? FindTransfer(best->from, to) : nullptr;
}

std::shared_ptr<const Transfer> Feed::GetTransfer(uint32 from, uint32 to)
{
	if (auto t = FindTransfer(from, to)) {
		return t;
	}
	if (!Active() || to != m_state.version || from >= to) {
		return nullptr; // the rows of an older version are gone
	}

	std::string error;
	auto        t = BuildTransfer(m_state, from, &error);
	if (!t) {
		LogError("Content feed: {}", error);
		return nullptr;
	}
	KeepTransfer(t);
	return t;
}

void Feed::KeepTransfer(std::shared_ptr<const Transfer> t)
{
	m_transfers.insert(m_transfers.begin(), t);

	// keep the current full transfer and the kKeptDeltas most recently used others
	size_t others = 0;
	for (size_t i = 0; i < m_transfers.size();) {
		const bool full = m_transfers[i]->from == 0 && m_transfers[i]->to == m_state.version;
		if (!full && ++others > kKeptDeltas) {
			m_transfers.erase(m_transfers.begin() + i);
			continue;
		}
		++i;
	}
}

std::vector<std::string> Feed::Answer(std::string_view request, uint64 now_ms)
{
	std::vector<std::string> out;
	if (!Active() || request.size() != sizeof(HailstoneContentRequest)) {
		return out;
	}

	HailstoneContentRequest r{};
	memcpy(&r, request.data(), sizeof(r));
	if (r.magic != HAILSTONE_CONTENT_REQUEST_MAGIC || r.format != HAILSTONE_CONTENT_FORMAT || r.piece_count == 0) {
		return out;
	}
	const uint32 piece_count = std::min(r.piece_count, HAILSTONE_CONTENT_MAX_PIECES);

	const auto restart = [&] {
		out.push_back(Header(HAILSTONE_CONTENT_KIND_RESTART, m_state.set_id, 0, m_state.version));
		return out;
	};

	// A version counts only in its set. A client that holds nothing (have_version 0) is not asked to restart.
	if (r.have_version != 0 && r.have_set != m_state.set_id) {
		return restart();
	}

	const uint32 to = r.want_version ? r.want_version : m_state.version;
	if (to > m_state.version) {
		return restart();
	}
	if (r.have_version == to) {
		out.push_back(Header(HAILSTONE_CONTENT_KIND_CURRENT, m_state.set_id, r.have_version, to));
		return out;
	}
	// A client ahead of the transfer it asks for (a content database put back to an older state under the same
	// set id) takes everything again: a body from 0 fits whatever it holds.
	const uint32 have = r.have_version < to ? r.have_version : 0;

	std::shared_ptr<const Transfer> t;
	if (to == m_state.version) {
		const uint32 from = DeltaBase(have);
		t = FindTransfer(from, to);
		if (!t) {
			// The full transfer is built at each apply and always kept. A delta is built when first asked for,
			// and a client chooses the version it claims to hold: metered, so that it cannot keep world building.
			// Over the limit the client gets the full transfer instead, which is always there: more bytes, but it
			// always makes progress, whatever other connections ask for.
			if (from != 0 && !m_builds.Take(1, now_ms)) {
				t = GetTransfer(0, to);
			}
			else {
				t = GetTransfer(from, to);
			}
		}
	}
	else {
		t = FindTransferFor(have, to); // an older version's rows are gone: only what is still kept
	}
	if (!t || r.first_piece >= t->Pieces()) {
		return restart();
	}

	const uint32 pieces = t->Pieces();
	const uint32 last   = std::min(pieces, r.first_piece + piece_count);
	for (uint32 piece = r.first_piece; piece < last; ++piece) {
		const size_t offset = static_cast<size_t>(piece) * HAILSTONE_CONTENT_PIECE_SIZE;
		const size_t size   = std::min<size_t>(HAILSTONE_CONTENT_PIECE_SIZE, t->data.size() - offset);

		std::string packet;
		packet.reserve(sizeof(HailstoneContentHeader) + size);
		Put32(packet, HAILSTONE_CONTENT_MAGIC);
		Put16(packet, HAILSTONE_CONTENT_FORMAT);
		Put16(packet, HAILSTONE_CONTENT_KIND_PIECE);
		Put64(packet, m_state.set_id);
		Put32(packet, t->from);
		Put32(packet, t->to);
		Put32(packet, piece);
		Put32(packet, pieces);
		Put32(packet, static_cast<uint32>(t->data.size()));
		Put32(packet, t->raw_size);
		packet.append(t->data, offset, size);
		out.push_back(std::move(packet));
	}
	return out;
}

std::string Feed::Status() const
{
	if (!Active()) {
		return "The content feed is off: nothing has been applied.";
	}

	std::map<uint8, std::pair<size_t, size_t>> counts; // domain -> rows, tombstones
	for (const auto& [key, row] : m_state.rows) {
		++(row.deleted ? counts[key.first].second : counts[key.first].first);
	}

	auto text = fmt::format("Content set {:016x}, version {}.", m_state.set_id, m_state.version);
	for (const auto& [domain, n] : counts) {
		text += fmt::format(" {}: {} rows", DomainName(domain), n.first);
		if (n.second) {
			text += fmt::format(" ({} deleted)", n.second);
		}
		text += ".";
	}
	return text;
}

bool Feed::EnsureTables(Database& db)
{
	// hs_content_feed: one row per fed row, tombstones included: the version at which it last changed and its
	// payload's hash. The registry columns (content-registry.md 5.3, slice R3c): who applied, and the segments the
	// version plays by. hs_content_versions: one row per version. hs_content_history (content-registry.md 5.3 and 11,
	// slice R6): one row per changed key per version; row_data is COMPRESS() of the source row as JSON
	// (common/content_history.h); history_from: the oldest version it rebuilds. The statements are in the engine DDL
	// registry (common/database/engine_ddl.cpp, hot-patch-ops.md 5.4).
	for (const char* name : {"hs_content_meta", "hs_content_feed", "hs_content_meta.registry", "hs_content_versions",
		"hs_content_history", "hs_content_meta.history_from"}) {
		if (!hs::db::EnsureEngineDdl(db, name)) {
			return false;
		}
	}
	return true;
}

std::vector<std::string> VersionSql(
	const VersionRecord& v, bool fresh, const std::function<std::string(const std::string&)>& escape)
{
	const auto cut = [](const std::string& s, size_t n) { return s.size() > n ? s.substr(0, n) : s; };
	const auto who  = escape(cut(v.applied_by, 64));
	std::vector<std::string> out;
	if (fresh) {
		out.emplace_back("DELETE FROM hs_content_versions");
	}
	out.push_back(
		fmt::format(
			"REPLACE INTO hs_content_versions (version, set_id, applied_by, kind, rollback_to, note, added, changed, "
			"removed, domains, warnings) VALUES ({}, {}, '{}', {}, {}, '{}', {}, {}, {}, {}, {})",
			v.version,
			v.set_id,
			who,
			v.kind,
			v.rollback_to ? std::to_string(v.rollback_to) : std::string("NULL"),
			escape(cut(v.note, 255)),
			v.added,
			v.changed,
			v.removed,
			v.domains,
			v.warnings
		)
	);
	out.push_back(fmt::format("UPDATE hs_content_meta SET applied_by = '{}' WHERE id = 1", who));
	return out;
}

std::string RegistryNoteSql(uint64 set_id, uint32 registry_version, uint64 build_hash)
{
	return fmt::format(
		"UPDATE hs_content_meta SET registry_version = {}, build_hash = {} WHERE id = 1 AND set_id = {}",
		registry_version,
		build_hash,
		set_id
	);
}

bool Feed::ReadJournal(Database& db, State& journal, std::string& error)
{
	State out;

	auto meta = db.QueryDatabase("SELECT set_id, version FROM hs_content_meta WHERE id = 1");
	if (!meta.Success()) {
		error = fmt::format("hs_content_meta could not be read: {}", meta.ErrorMessage());
		return false;
	}
	if (meta.RowCount() == 0) {
		journal = std::move(out); // nothing applied yet
		return true;
	}
	{
		auto row    = meta.begin();
		out.set_id  = Strings::ToUnsignedBigInt(row[0]);
		out.version = Strings::ToUnsignedInt(row[1]);
	}

	auto rows = db.QueryDatabase("SELECT domain, row_key, version, hash, deleted, resend FROM hs_content_feed");
	if (!rows.Success()) {
		error = fmt::format("hs_content_feed could not be read: {}", rows.ErrorMessage());
		return false;
	}
	for (auto row = rows.begin(); row != rows.end(); ++row) {
		Stored s;
		s.version = Strings::ToUnsignedInt(row[2]);
		s.hash    = Strings::ToUnsignedBigInt(row[3]);
		s.deleted = Strings::ToUnsignedInt(row[4]) != 0;
		s.resend  = Strings::ToUnsignedInt(row[5]) != 0;
		out.rows.emplace(RowKey{static_cast<uint8>(Strings::ToUnsignedInt(row[0])), row[1]}, std::move(s));
	}

	journal = std::move(out);
	return true;
}

std::vector<std::string> JournalSql(
	const State&                                           next,
	const Changes&                                         changes,
	const std::function<std::string(const std::string&)>& escape
)
{
	std::vector<std::string> out;

	if (changes.fresh) {
		// rows of a set whose hs_content_meta row is gone
		out.emplace_back("DELETE FROM hs_content_feed");
	}

	const size_t             batch = 1000;
	std::vector<std::string> values;
	const auto               flush = [&] {
		out.push_back(
			fmt::format(
				"INSERT INTO hs_content_feed (domain, row_key, version, hash, deleted) VALUES {} "
				"ON DUPLICATE KEY UPDATE version = VALUES(version), hash = VALUES(hash), deleted = VALUES(deleted), "
				"resend = 0", // a row marked resend is among the changed ones (Plan)
				Strings::Join(values, ",")
			)
		);
		values.clear();
	};

	for (const auto& key : changes.keys) {
		const auto it = next.rows.find(key);
		if (it == next.rows.end()) {
			continue;
		}
		values.push_back(
			fmt::format(
				"({},'{}',{},{},{})",
				key.first,
				escape(key.second),
				it->second.version,
				it->second.hash,
				it->second.deleted ? 1 : 0
			)
		);
		if (values.size() >= batch) {
			flush();
		}
	}
	if (!values.empty()) {
		flush();
	}

	out.push_back(
		fmt::format(
			"INSERT INTO hs_content_meta (id, set_id, version) VALUES (1, {}, {}) "
			"ON DUPLICATE KEY UPDATE set_id = VALUES(set_id), version = VALUES(version)",
			next.set_id,
			next.version
		)
	);
	return out;
}

bool Feed::WriteJournalBody(
	Database& db, const State& next, const Changes& changes, std::string& error, ApplyContext* ctx
)
{
	const auto statements = JournalSql(next, changes, [&](const std::string& s) { return db.Escape(s); });
	for (const auto& sql : statements) {
		auto r = db.QueryDatabase(sql, false);
		if (!r.Success()) {
			const bool meta = sql.rfind("INSERT INTO hs_content_meta", 0) == 0;
			error = fmt::format(
				"{} could not be written: {}",
				meta ? "hs_content_meta" : "hs_content_feed",
				r.ErrorMessage()
			);
			return false;
		}
	}

	// the domain handlers' own tables, in the same transaction
	if (ctx) {
		std::string why;
		if (!WriteHandlers(*ctx, why)) {
			error = fmt::format("a domain handler's data could not be written: {}", why);
			return false;
		}
	}

	if (db.TransactionStrictFailed()) {
		error = "the journal could not be written: a statement in the transaction failed";
		return false;
	}
	return true;
}

bool Feed::WriteJournal(Database& db, const State& next, const Changes& changes, std::string& error, ApplyContext* ctx)
{
	if (!db.TransactionBeginStrict().Success()) {
		error = "the journal's transaction could not start";
		return false;
	}
	if (!WriteJournalBody(db, next, changes, error, ctx)) {
		db.TransactionRollbackStrict();
		return false;
	}
	if (db.TransactionStrictFailed()) {
		db.TransactionRollbackStrict();
		error = "the journal could not be written: a statement in the transaction failed";
		return false;
	}
	auto commit = db.TransactionCommitStrict();
	if (!commit.Success()) {
		db.TransactionRollbackStrict();
		error = fmt::format("the journal could not be committed: {}", commit.ErrorMessage());
		return false;
	}
	return true;
}

bool Feed::MarkResend(Database& db, const std::vector<RowKey>& keys, std::string& error)
{
	// Not one transaction: a mark that stays after a failure here only costs that row a new version later.
	const size_t             batch = 1000;
	uint8                    domain = 0;
	std::vector<std::string> names;
	const auto               flush = [&]() {
		if (names.empty()) {
			return true;
		}
		auto r = db.QueryDatabase(
			fmt::format(
				"UPDATE hs_content_feed SET resend = 1 WHERE domain = {} AND row_key IN ({})",
				domain,
				Strings::Join(names, ",")
			),
			false
		);
		names.clear();
		if (!r.Success()) {
			error = fmt::format("hs_content_feed could not be written: {}", r.ErrorMessage());
			return false;
		}
		return true;
	};

	for (const auto& key : keys) {
		if (ServerOnly(key.first)) {
			continue; // clients never get it, so nothing is owed to them
		}
		if ((key.first != domain || names.size() >= batch) && !flush()) {
			return false;
		}
		domain = key.first;
		names.push_back(fmt::format("'{}'", db.Escape(key.second)));
	}
	return flush();
}

bool Feed::ReadSource(Database& db, Rows& rows, std::string& error)
{
	Rows out;

	const auto failed = [&](const char* table, MySQLRequestResult& r) {
		error = fmt::format("{} could not be read: {}", table, r.ErrorMessage());
		return false;
	};

	{
		auto r = db.QueryDatabase("SELECT `type`, `id`, `value` FROM db_str");
		if (!r.Success()) {
			return failed("db_str", r);
		}
		for (auto row = r.begin(); row != r.end(); ++row) {
			out.push_back(StringRow(Strings::ToBigInt(row[0]), Strings::ToBigInt(row[1]), row[2] ? row[2] : ""));
		}
	}

	{
		for (auto& [id, line] : SpellsNewRepository::GetSpellFileLinesById(db)) {
			out.push_back(SpellRow(id, line));
		}
		// an empty spell table is a failed read, not thousands of deletes
		if (out.empty() || out.back().domain != HAILSTONE_CONTENT_DOMAIN_SPELLS) {
			error = "spells_new could not be read, or is empty";
			return false;
		}
	}

	{
		auto r = db.QueryDatabase(fmt::format("SELECT {} FROM base_data", BaseDataRepository::ColumnsRaw()));
		if (!r.Success()) {
			return failed("base_data", r);
		}
		const int columns = static_cast<int>(BaseDataRepository::Columns().size());
		for (auto row = r.begin(); row != r.end(); ++row) {
			std::vector<const char*> fields(columns);
			for (int i = 0; i < columns; ++i) {
				fields[i] = row[i];
			}
			out.push_back(
				BaseDataRow(Strings::ToBigInt(row[0] ? row[0] : ""), Strings::ToBigInt(row[1] ? row[1] : ""), FileLine(fields))
			);
		}
	}

	{
		auto r = db.QueryDatabase("SELECT `class_id`, `skill_id`, `level`, `cap` FROM skill_caps");
		if (!r.Success()) {
			return failed("skill_caps", r);
		}
		std::vector<SkillCap> caps;
		caps.reserve(r.RowCount());
		for (auto row = r.begin(); row != r.end(); ++row) {
			SkillCap c;
			c.class_id = Strings::ToBigInt(row[0] ? row[0] : "");
			c.skill_id = Strings::ToBigInt(row[1] ? row[1] : "");
			c.level    = Strings::ToBigInt(row[2] ? row[2] : "");
			c.cap      = Strings::ToBigInt(row[3] ? row[3] : "");
			caps.push_back(c);
		}
		if (!SkillCapRows(caps, out, error)) {
			return false;
		}
	}

	{
		auto r = db.QueryDatabase(
			"SELECT `zoneidnumber`, `short_name`, `long_name`, `expansion` FROM zone WHERE `version` = 0 ORDER BY `id`"
		);
		if (!r.Success()) {
			return failed("zone", r);
		}
		for (auto row = r.begin(); row != r.end(); ++row) {
			out.push_back(
				ZoneRow(
					Strings::ToBigInt(row[0] ? row[0] : ""),
					row[1] ? row[1] : "",
					row[2] ? row[2] : "",
					Strings::ToBigInt(row[3] ? row[3] : "0")
				)
			);
		}
	}

	// every other domain, through its registered handler
	if (!ReadHandlerRows(db, out, error)) {
		return false;
	}

	rows = std::move(out);
	return true;
}

ApplyResult Feed::Apply(Database& db)
{
	ApplyInput in;
	in.kind           = ApplyKind::Apply;
	in.who            = "world";
	in.feed_loaded    = m_loaded;
	in.served_set     = m_state.set_id;
	in.served_version = m_state.version;
	return Adopt(RunApply(db, in));
}

ApplyResult Feed::Adopt(ApplyOutput&& out)
{
	ApplyResult result;
	result.busy = out.busy;

	if (!out.ok) {
		const auto& why   = out.error.empty() ? std::string("it failed") : out.error;
		const bool  check = out.kind == ApplyKind::Check || out.kind == ApplyKind::CheckAll;
		if (check && !out.busy && out.problems.empty()) {
			// a read failed (or the session was lost): nothing was judged, so it is no content problem
			result.message = fmt::format("Content check failed: {}", why);
		}
		else if (check && !out.busy) {
			// a check serves nothing either way: the reasons are the answer
			result.message = fmt::format(
				"Content check refused: {} problem{}: {}",
				out.problems.size(),
				out.problems.size() == 1 ? "" : "s",
				why
			);
			if (!out.warnings.empty()) {
				result.message += fmt::format(". {} warnings (in world's log)", out.warnings.size());
			}
		}
		else if (out.busy) {
			result.message = fmt::format("Content not applied: {}", why);
		}
		else if (!m_loaded && out.restored) {
			// A client that syncs now holds this version without the rows left out; RunApply marked them resend
			SetState(std::move(*out.restored));
			if (out.full && out.full->from == 0 && out.full->to == m_state.version) {
				KeepTransfer(out.full);
			}
			result.message = fmt::format(
				"Content not applied: {}. Serving version {} as last applied ({} of {} rows)",
				why,
				m_state.version,
				m_state.rows.size(),
				out.journal_rows
			);
		}
		else if (!m_loaded && !out.restore_error.empty()) {
			result.message = fmt::format(
				"Content not applied: {}. Version {} cannot be served either ({}). The content feed is off",
				why,
				out.journal_version,
				out.restore_error
			);
		}
		else if (Active()) {
			result.message = fmt::format("Content not applied: {}. Still at version {}", why, m_state.version);
		}
		else {
			result.message = fmt::format("Content not applied: {}. The content feed is off", why);
		}
		return result;
	}

	result.ok      = true;
	result.changes = out.changes;

	// a check writes and serves nothing; an adopt that found nothing new leaves the served state as it is
	const bool check = out.kind == ApplyKind::Check || out.kind == ApplyKind::CheckAll;
	if (check || (out.kind == ApplyKind::Adopt && !out.changed)) {
		result.message = out.message;
		return result;
	}
	// an adopt queued behind an apply was asked against an older served version: what it found is served already
	if (out.kind == ApplyKind::Adopt && m_loaded && out.next.set_id == m_state.set_id &&
		out.next.version <= m_state.version) {
		result.message = fmt::format("Content version {} is already served", m_state.version);
		return result;
	}

	// An apply measured its changes from the journal it read. When that journal is not what this feed serves (a
	// version another process journaled that world never adopted, or one adopted after the job was asked), what
	// the zones and world's own copies must reload is everything from the served version up to the new one.
	const uint32 served_before = m_state.version;
	bool         caught_up     = false; // nothing new was journaled, but the feed moves up to the journal
	if (out.kind != ApplyKind::Adopt && m_loaded &&
		(m_state.set_id != out.journal_set || m_state.version != out.journal_version)) {
		const bool fresh = m_state.set_id != out.next.set_id;
		if (fresh || out.next.version > m_state.version) {
			caught_up   = !out.changed;
			// the apply's own mask (a drift repair has no journal row) and what handlers wrote since the served
			// version (content_domains.h, moved) are kept
			const uint32 kept = fresh ? 0 : out.changes.domains | out.moved_domains;
			out.changes       = ChangesSince(out.next, fresh, fresh ? 0 : m_state.version);
			out.changes.domains |= kept;
			out.changed = true;
		}
	}
	result.changes = out.changes;
	result.changed = out.changed;
	SetState(std::move(out.next));

	// built on the worker, so the first login after a change does not wait for it
	if (out.full && out.full->from == 0 && out.full->to == m_state.version) {
		KeepTransfer(out.full);
	}
	else {
		GetTransfer(0, m_state.version);
	}

	if (out.kind == ApplyKind::Adopt) {
		result.message = out.message;
	}
	else if (caught_up) {
		result.message = fmt::format(
			"Content unchanged since the journal's version {} (set {:016x}), which this server now serves: {} rows "
			"changed since version {}",
			m_state.version,
			m_state.set_id,
			result.changes.keys.size(),
			served_before
		);
	}
	else if (out.changed) {
		result.message = fmt::format(
			"Content {}: version {} (set {:016x}), {} added, {} changed, {} removed",
			out.rollback_to ? fmt::format("rolled back to version {}", out.rollback_to) : std::string("applied"),
			m_state.version,
			m_state.set_id,
			result.changes.added,
			result.changes.changed,
			result.changes.removed
		);
	}
	else {
		result.message = fmt::format("Content unchanged: version {} (set {:016x})", m_state.version, m_state.set_id);
	}
	// slice R6: what a selective apply left out, and where history starts
	if (out.held) {
		result.message += fmt::format(". {} edited rows not selected stay unapplied", out.held);
	}
	if (out.baseline && out.changed) {
		result.message += fmt::format(". Content history starts at this version ({} rows)", out.history_rows);
	}
	// the domain handlers' warnings (an unknown policy key, ...) reach the GM with the result
	if (!out.warnings.empty()) {
		result.message += ". Warnings: " + ErrorText(out.warnings);
	}
	return result;
}

} // namespace hs::content
