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
#include "common/hailstone/resume_move.h"

#include "common/emu_opcodes.h"
#include "common/hailstone/resync.h"

#include <algorithm>
#include <cstring>
#include <unordered_map>

namespace hs::resume::move {

namespace {

class Writer {
public:
	void U8(uint8 v) { m_out.push_back(static_cast<char>(v)); }
	void U16(uint16 v) { Le(v, 2); }
	void U32(uint32 v) { Le(v, 4); }
	void U64(uint64 v) { Le(v, 8); }
	void Str(const std::string &s, size_t max)
	{
		const size_t n = std::min(s.size(), max);
		U8(static_cast<uint8>(n));
		m_out.append(s.data(), n);
	}
	void Bytes(const std::string &s)
	{
		U32(static_cast<uint32>(s.size()));
		m_out.append(s);
	}
	std::string Take() { return std::move(m_out); }

private:
	void Le(uint64 v, int n)
	{
		for (int i = 0; i < n; ++i) {
			m_out.push_back(static_cast<char>((v >> (8 * i)) & 0xFF));
		}
	}
	std::string m_out;
};

class Reader {
public:
	explicit Reader(std::string_view b) : m_b(b) {}
	bool U8(uint8 &v) { uint64 x; if (!Le(x, 1)) return false; v = static_cast<uint8>(x); return true; }
	bool U16(uint16 &v) { uint64 x; if (!Le(x, 2)) return false; v = static_cast<uint16>(x); return true; }
	bool U32(uint32 &v) { uint64 x; if (!Le(x, 4)) return false; v = static_cast<uint32>(x); return true; }
	bool U64(uint64 &v) { return Le(v, 8); }
	bool Str(std::string &s)
	{
		uint8 n = 0;
		if (!U8(n) || m_b.size() - m_at < n) {
			return false;
		}
		s.assign(m_b.data() + m_at, n);
		m_at += n;
		return true;
	}
	bool Bytes(std::string &s, size_t max)
	{
		uint32 n = 0;
		if (!U32(n) || n > max || m_b.size() - m_at < n) {
			return false;
		}
		s.assign(m_b.data() + m_at, n);
		m_at += n;
		return true;
	}
	size_t Left() const { return m_b.size() - m_at; }

private:
	bool Le(uint64 &v, int n)
	{
		if (m_b.size() - m_at < static_cast<size_t>(n)) {
			return false;
		}
		v = 0;
		for (int i = 0; i < n; ++i) {
			v |= uint64(static_cast<uint8>(m_b[m_at + i])) << (8 * i);
		}
		m_at += n;
		return true;
	}
	std::string_view m_b;
	size_t           m_at = 0;
};

constexpr size_t kSlotNameMax  = 63;
constexpr size_t kSlotLsKeyMax = 29;
constexpr size_t kChunkPacketMax = 65535; // one client packet in a chunk (a client packet is far smaller)
constexpr size_t kChunkPacketsMax = 4096;
constexpr size_t kOpcodeNameMax  = 63;

} // namespace

// ---------------------------------------------------------------------------------------------------------------------
// the session blob

std::string EncodeSessionBlob(const SessionBlob &blob)
{
	Writer w;
	w.U8(blob.slot ? kSessionBlobFormat : 1);
	w.U64(blob.session);
	w.U32(blob.resync_seq);
	w.U32(blob.attaches);
	if (!blob.slot) {
		return w.Take();
	}
	const MoveSlot &s = *blob.slot;
	w.U8(s.seamless ? 1 : 0);
	w.U32(s.move_id);
	w.U32(s.account_id);
	w.U32(s.lsaccount_id);
	w.U16(static_cast<uint16>(s.admin));
	w.U8(s.tellsoff ? 1 : 0);
	w.U16(s.protocol);
	w.U32(s.caps);
	w.U32(s.content);
	w.U8(s.zoning ? 1 : 0);
	w.U8(s.local ? 1 : 0);
	w.U16(s.entity_id);
	w.U32(s.wid);
	w.U64(s.lease_token);
	w.U32(s.generation);
	w.U8(s.client_version);
	w.U32(s.ip);
	w.U16(s.port);
	w.Str(s.name, kSlotNameMax);
	w.Str(s.lskey, kSlotLsKeyMax);
	return w.Take();
}

bool DecodeSessionBlob(std::string_view bytes, SessionBlob &out, std::string &error)
{
	out = SessionBlob{};
	Reader r(bytes);
	uint8  format = 0;
	if (!r.U8(format) || (format != 1 && format != kSessionBlobFormat)) {
		error = bytes.empty() ? "empty" : "format " + std::to_string(format);
		return false;
	}
	if (!r.U64(out.session) || !r.U32(out.resync_seq) || !r.U32(out.attaches)) {
		error = "short (" + std::to_string(bytes.size()) + " bytes)";
		return false;
	}
	if (format == 1) {
		return true;
	}
	MoveSlot s;
	uint8    seamless = 0, tellsoff = 0, zoning = 0, local = 0;
	uint16   admin = 0;
	if (!r.U8(seamless) || !r.U32(s.move_id) || !r.U32(s.account_id) || !r.U32(s.lsaccount_id) || !r.U16(admin) ||
	    !r.U8(tellsoff) || !r.U16(s.protocol) || !r.U32(s.caps) || !r.U32(s.content) || !r.U8(zoning) ||
	    !r.U8(local) || !r.U16(s.entity_id) || !r.U32(s.wid) || !r.U64(s.lease_token) || !r.U32(s.generation) ||
	    !r.U8(s.client_version) || !r.U32(s.ip) || !r.U16(s.port) || !r.Str(s.name) || !r.Str(s.lskey)) {
		error = "a move slot cut short (" + std::to_string(bytes.size()) + " bytes)";
		return false;
	}
	s.seamless = seamless != 0;
	s.admin    = static_cast<int16>(admin);
	s.tellsoff = tellsoff != 0;
	s.zoning   = zoning != 0;
	s.local    = local != 0;
	out.slot   = std::move(s);
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// the way out

MoveOutChoice ChooseMoveOut(const MoveOutInputs &in)
{
	MoveOutChoice c;
	if (!in.has_cap) {
		c.why = "no resume capability (bit 3)";
	}
	else if (!in.rule_on) {
		c.why = "World:HailstoneResume is off";
	}
	else if (!in.offered) {
		c.why = "no offer went out to it (its client is not armed)";
	}
	else if (!in.session) {
		c.why = "no play session";
	}
	else if (!in.connected) {
		c.why = "not in the zone on a live stream";
	}
	else if (!in.key) {
		c.why = "no resume key";
	}
	else if (!in.target) {
		c.why = "the target gave no endpoint for its clients";
	}
	else {
		c.way = MoveOutWay::Seamless;
	}
	return c;
}

const char *MoveOutWayName(MoveOutWay way)
{
	return way == MoveOutWay::Seamless ? "seamless" : "loading screen";
}

// ---------------------------------------------------------------------------------------------------------------------
// `move`

OfferBuild BuildMove(
	const OfferIdentity &who, uint32 move_id, uint32 flags, uint16 deadline_s, uint32 generation, uint32 lifetime_s,
	const KeyRing &ring, uint32 now_s, const std::vector<Target> &targets, std::vector<uint8> &out,
	HailstoneResumeToken *token
)
{
	out.clear();
	if (who.session == 0 || who.character_id == 0) {
		return OfferBuild::NoSession;
	}
	if (!ring.current) {
		return OfferBuild::NoKey;
	}
	if (targets.empty() || targets.size() > HAILSTONE_RESUME_TARGETS_MAX ||
	    !std::all_of(targets.begin(), targets.end(), [](const Target &t) { return ValidTarget(t); })) {
		return OfferBuild::BadTarget;
	}
	HailstoneResumeToken t{};
	t.flags        = HAILSTONE_RESUME_TOKEN_FOR_MOVE;
	t.session      = who.session;
	t.character_id = who.character_id;
	t.account_id   = who.account_id;
	t.zone_id      = who.zone_id;
	t.instance_id  = who.instance_id;
	t.entity_id    = who.entity_id;
	t.generation   = generation;
	t.caps         = who.caps;
	t.protocol     = who.protocol;
	t.issuer       = who.issuer;
	if (!IssueToken(t, ring, now_s, lifetime_s)) {
		return OfferBuild::NoKey;
	}
	HailstoneResumeMove m{};
	m.move_id    = move_id;
	m.flags      = flags;
	m.deadline_s = deadline_s;
	std::memcpy(m.token, &t, sizeof(t));
	out = EncodeMove(m, targets);
	if (out.empty()) {
		return OfferBuild::BadTarget;
	}
	if (token) {
		*token = t;
	}
	return OfferBuild::Ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// input

void QueuedInput::Add(InputPacket p, InputKind kind)
{
	if (kind == InputKind::Position) {
		++m_dropped_positions;
		return;
	}
	m_bytes += CostOf(p);
	m_items.push_back(Item{std::move(p), kind});
	// over the budget: the oldest chat lines go first; nothing else is ever dropped
	while (m_bytes > m_max) {
		auto it = std::find_if(m_items.begin(), m_items.end(), [](const Item &i) { return i.kind == InputKind::Chat; });
		if (it == m_items.end()) {
			break;
		}
		m_bytes -= CostOf(it->p);
		m_items.erase(it);
		++m_dropped_chat;
	}
}

std::vector<InputPacket> QueuedInput::Take()
{
	std::vector<InputPacket> out;
	out.reserve(m_items.size());
	for (auto &i : m_items) {
		out.push_back(std::move(i.p));
	}
	m_items.clear();
	m_bytes = 0;
	return out;
}

std::string_view OpcodeNameOf(uint16 emu_opcode)
{
	if (emu_opcode == 0 || emu_opcode >= _maxEmuOpcode || !OpcodeNames[emu_opcode]) {
		return {};
	}
	return OpcodeNames[emu_opcode];
}

uint16 OpcodeByName(std::string_view name)
{
	static const std::unordered_map<std::string_view, uint16> by_name = [] {
		std::unordered_map<std::string_view, uint16> m;
		for (uint32 op = 1; op < _maxEmuOpcode; ++op) {
			if (OpcodeNames[op] && OpcodeNames[op][0] != '\0') {
				m.emplace(OpcodeNames[op], static_cast<uint16>(op));
			}
		}
		return m;
	}();
	if (name.empty()) {
		return 0;
	}
	const auto it = by_name.find(name);
	return it == by_name.end() ? 0 : it->second;
}

std::string EncodeSessionChunk(const SessionChunk &c)
{
	Writer w;
	w.U32(c.character_id);
	w.U32(c.seq);
	w.U8(c.flags);
	w.U32(c.dropped_chat);
	w.U16(static_cast<uint16>(std::min<size_t>(c.input.size(), kChunkPacketsMax)));
	size_t n = 0;
	for (const auto &p : c.input) {
		if (n++ >= kChunkPacketsMax) {
			break;
		}
		w.Str(std::string(OpcodeNameOf(p.opcode)), kOpcodeNameMax);
		w.Bytes(p.bytes.size() > kChunkPacketMax ? p.bytes.substr(0, kChunkPacketMax) : p.bytes);
	}
	return w.Take();
}

bool DecodeSessionChunk(std::string_view bytes, SessionChunk &out, std::string &error)
{
	out = SessionChunk{};
	Reader r(bytes);
	uint16 count = 0;
	if (!r.U32(out.character_id) || !r.U32(out.seq) || !r.U8(out.flags) || !r.U32(out.dropped_chat) || !r.U16(count)) {
		error = "a session chunk cut short";
		return false;
	}
	if (out.character_id == 0) {
		error = "a session chunk for character 0";
		return false;
	}
	out.input.reserve(count);
	for (uint16 i = 0; i < count; ++i) {
		InputPacket p;
		std::string name;
		if (!r.Str(name) || !r.Bytes(p.bytes, kChunkPacketMax)) {
			error = "a session chunk's packet " + std::to_string(i) + " cut short";
			return false;
		}
		p.opcode = OpcodeByName(name);
		if (p.opcode == 0) {
			++out.unknown_opcodes;
		}
		out.input.push_back(std::move(p));
	}
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// the fence

void FenceWait::Start(uint32 move_id, uint64 now_ms)
{
	*this      = FenceWait{};
	m_move_id  = move_id;
	m_start_ms = now_ms;
	m_started  = true;
}

bool FenceWait::OnFence(uint32 move_id, uint64 now_ms)
{
	if (!m_started || m_fenced || move_id != m_move_id) {
		return false;
	}
	m_fenced   = true;
	m_fence_ms = now_ms;
	return true;
}

bool FenceWait::TimedOut(uint64 now_ms) const
{
	return m_started && !m_fenced && now_ms >= m_start_ms + kFenceWaitMs;
}

// ---------------------------------------------------------------------------------------------------------------------
// the arrival

bool ArrivalGate::OnChunk(const SessionChunk &c)
{
	if (m_last || c.seq != m_next_seq) {
		return false;
	}
	++m_next_seq;
	if (c.flags & kChunkLast) {
		m_last       = true;
		m_last_flags = c.flags;
	}
	return true;
}

bool ArrivalGate::FenceDone(uint64 now_ms) const
{
	if (m_last) {
		return true;
	}
	return m_commit_ms != 0 && now_ms >= m_commit_ms + kFenceWaitMs + kFenceSlackMs;
}

ArrivalGate::HelloStep ArrivalGate::ForHello(uint64 held_ms, uint64 now_ms) const
{
	if (m_built && FenceDone(now_ms)) {
		return HelloStep::Attach;
	}
	if (now_ms < held_ms + kHelloHoldMaxMs) {
		return HelloStep::Wait;
	}
	// held as long as a hello may be: a built placeholder attaches anyway (input that comes later is late, and logged);
	// one not built yet cannot take the stream
	return m_built ? HelloStep::Attach : HelloStep::GiveUp;
}

const char *HelloStepName(ArrivalGate::HelloStep s)
{
	switch (s) {
		case ArrivalGate::HelloStep::Attach: return "attach";
		case ArrivalGate::HelloStep::Wait:   return "wait";
		case ArrivalGate::HelloStep::GiveUp: return "give up";
		case ArrivalGate::HelloStep::Over:   return "over";
	}
	return "?";
}

HelloRefusal RefusalFor(ArrivalGate::HelloStep s)
{
	if (s == ArrivalGate::HelloStep::Over) {
		return HelloRefusal{HAILSTONE_RESUME_REFUSED_NOT_HERE, 0};
	}
	return HelloRefusal{HAILSTONE_RESUME_REFUSED_LOADING, 500};
}

bool SpawnGoesTo(const SpawnPeer &peer, bool kept_entity_id)
{
	if (peer.self || peer.unattached_placeholder) {
		return false;
	}
	return !(peer.same_move_seamless && kept_entity_id);
}

AttachPlan PlanMoveAttach(bool buffer_overflowed)
{
	AttachPlan p;
	p.attach         = true;
	p.from_hold      = false;
	p.accepted_flags = 0;
	p.resync_reason  = HAILSTONE_RESYNC_REASON_MOVE;
	p.resync_scope   = ResyncScopeFor(p.resync_reason, buffer_overflowed);
	p.resume_kind    = ResumeMove;
	return p;
}

} // namespace hs::resume::move
