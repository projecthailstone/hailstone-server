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
#include "common/hs_zone_move.h"

#include <algorithm>
#include <chrono>
#include <cstring>

namespace hs::zone_move {

namespace {

void PutU16(std::string &o, uint16_t v)
{
	o.push_back(static_cast<char>(v & 0xFF));
	o.push_back(static_cast<char>((v >> 8) & 0xFF));
}

void PutU32(std::string &o, uint32_t v)
{
	for (int i = 0; i < 4; ++i) {
		o.push_back(static_cast<char>((v >> (8 * i)) & 0xFF));
	}
}

uint16_t GetU16(std::string_view b, size_t at)
{
	return static_cast<uint16_t>(static_cast<uint8_t>(b[at]) | (static_cast<uint8_t>(b[at + 1]) << 8));
}

uint32_t GetU32(std::string_view b, size_t at)
{
	uint32_t v = 0;
	for (int i = 0; i < 4; ++i) {
		v |= static_cast<uint32_t>(static_cast<uint8_t>(b[at + i])) << (8 * i);
	}
	return v;
}

std::string BoundedString(const char *p, size_t n)
{
	size_t len = 0;
	while (len < n && p[len] != '\0') {
		++len;
	}
	return std::string(p, len);
}

uint64_t Since(uint64_t now, uint64_t then) { return now >= then ? now - then : 0; }

std::string JsonString(const nlohmann::json &b, const char *key)
{
	auto it = b.find(key);
	return it != b.end() && it->is_string() ? it->get<std::string>() : std::string();
}

uint64_t JsonU64(const nlohmann::json &b, const char *key)
{
	auto it = b.find(key);
	if (it == b.end() || !it->is_number()) {
		return 0;
	}
	if (it->is_number_unsigned()) {
		return it->get<uint64_t>();
	}
	if (it->is_number_integer()) {
		const int64_t v = it->get<int64_t>();
		return v < 0 ? 0 : static_cast<uint64_t>(v);
	}
	const double d = it->get<double>();
	return d < 0 ? 0 : static_cast<uint64_t>(d);
}

bool JsonBool(const nlohmann::json &b, const char *key, bool def = false)
{
	auto it = b.find(key);
	return it != b.end() && it->is_boolean() ? it->get<bool>() : def;
}

} // namespace

const char *FrameKindName(FrameKind k)
{
	switch (k) {
		case FrameKind::Control: return "control";
		case FrameKind::State: return "state";
		case FrameKind::Forward: return "forward";
		case FrameKind::CopyControl: return "copy-control";
		case FrameKind::CopyState: return "copy-state";
		case FrameKind::Session: return "session";
		case FrameKind::CopyKept: return "copy-kept";
	}
	return "unknown";
}

std::string EncodeFrame(const Frame &f)
{
	std::string o;
	o.reserve(kFrameHeader + f.payload.size());
	o.push_back(static_cast<char>(f.kind));
	o.push_back(static_cast<char>(kFrameFormat));
	PutU16(o, 0);
	PutU32(o, f.move_id);
	o.append(f.payload);
	return o;
}

bool DecodeFrame(std::string_view bytes, Frame &out, std::string &error)
{
	if (bytes.size() < kFrameHeader) {
		error = "frame shorter than its header";
		return false;
	}
	const auto kind = static_cast<uint8_t>(bytes[0]);
	if (kind < 1 || kind > 7) {
		error = "unknown frame kind " + std::to_string(kind);
		return false;
	}
	if (static_cast<uint8_t>(bytes[1]) != kFrameFormat) {
		error = "unknown frame format " + std::to_string(static_cast<uint8_t>(bytes[1]));
		return false;
	}
	out.kind    = static_cast<FrameKind>(kind);
	out.move_id = GetU32(bytes, 4);
	out.payload.assign(bytes.substr(kFrameHeader));
	return true;
}

std::string ControlFrame(uint32_t move_id, const nlohmann::json &body)
{
	return EncodeFrame(Frame{FrameKind::Control, move_id, body.dump()});
}

std::string EncodeForward(uint16_t opcode, std::string_view message)
{
	std::string o;
	o.reserve(2 + message.size());
	PutU16(o, opcode);
	o.append(message);
	return o;
}

bool DecodeForward(std::string_view payload, uint16_t &opcode, std::string &message, std::string &error)
{
	if (payload.size() < 2) {
		error = "forward without its opcode";
		return false;
	}
	opcode = GetU16(payload, 0);
	message.assign(payload.substr(2));
	return true;
}

const char *ModeName(Mode m) { return m == Mode::Bytes ? "bytes" : "shadow"; }

bool ParseMode(const std::string &name, Mode &out)
{
	if (name.empty() || name == "shadow") {
		out = Mode::Shadow;
		return true;
	}
	if (name == "bytes") {
		out = Mode::Bytes;
		return true;
	}
	return false;
}

const char *FaultName(Fault f)
{
	switch (f) {
		case Fault::None: return "";
		case Fault::RefuseFormat: return "refuse_format";
		case Fault::DigestMismatch: return "digest_mismatch";
	}
	return "";
}

bool ParseFault(const std::string &name, Fault &out)
{
	if (name.empty() || name == "none") {
		out = Fault::None;
	}
	else if (name == "refuse_format") {
		out = Fault::RefuseFormat;
	}
	else if (name == "digest_mismatch") {
		out = Fault::DigestMismatch;
	}
	else {
		return false;
	}
	return true;
}

bool PlanFromHosts(const nlohmann::json &hosts, const std::string &zone, uint32_t instance_id,
                   const std::string &target, MovePlan &out, int &status, std::string &error)
{
	out    = MovePlan{};
	status = 409;
	if (!hosts.is_array()) {
		error = "no zone hosts";
		return false;
	}
	const auto runs = [&](const nlohmann::json &h) {
		const auto zones = h.find("zones");
		if (zones == h.end() || !zones->is_array()) {
			return false;
		}
		for (const auto &z : *zones) {
			if (z.is_object() && JsonString(z, "zone") == zone && JsonU64(z, "instance_id") == instance_id) {
				return true;
			}
		}
		return false;
	};
	const nlohmann::json *to   = nullptr;
	const nlohmann::json *from = nullptr;
	for (const auto &h : hosts) {
		if (!h.is_object()) {
			continue;
		}
		const std::string name = JsonString(h, "host");
		if (name == target) {
			to = &h;
			continue;
		}
		if (runs(h) && JsonBool(h, "connected")) {
			if (!out.source.empty()) {
				error = "the zone runs on two hosts (" + out.source + ", " + name + "): a move is under way";
				return false;
			}
			out.source = name;
			from       = &h;
		}
	}
	if (out.source.empty()) {
		status = 404;
		error  = "no connected zone host runs " + zone + (instance_id ? "@" + std::to_string(instance_id) : "");
		return false;
	}
	if (!to) {
		status = 404;
		error  = "no zone host named " + target;
		return false;
	}
	if (!JsonBool(*to, "connected")) {
		error = "the target host " + target + " is not connected";
		return false;
	}
	if (!JsonBool(*to, "accepting", true)) {
		error = "the target host " + target + " takes no zones (draining)";
		return false;
	}
	if (runs(*to)) {
		error = "the target host runs the zone already";
		return false;
	}
	out.address = JsonString(*to, "state_address");
	if (out.address.empty()) {
		out.address = JsonString(*to, "local_address");
	}
	if (out.address.empty()) {
		out.address = JsonString(*to, "address");
	}
	out.client_address       = JsonString(*to, "address");
	out.client_local_address = JsonString(*to, "local_address");
	// two hosts of one hs-node share its network namespace: the state link goes over loopback, which needs no
	// published TCP port (the test server publishes the zone ports for UDP only; wave 14 live run: "no state link")
	const std::string from_node = from ? JsonString(*from, "node") : std::string();
	if (!from_node.empty() && from_node == JsonString(*to, "node")) {
		out.address = "127.0.0.1";
	}
	const uint64_t port = JsonU64(*to, "resume_port");
	if (out.address.empty() || port == 0 || port > 65535) {
		error = "the target host " + target + " gave no address or resume port in its hello";
		return false;
	}
	out.state_port = static_cast<uint16_t>(port);
	return true;
}

nlohmann::json MoveRequestJson(const MoveRequest &r)
{
	nlohmann::json j = {
		{"zone", r.zone},
		{"zone_id", r.zone_id},
		{"instance", r.instance_id},
		{"target", r.target},
		{"address", r.address},
		{"state_port", r.state_port},
		{"client_address", r.client_address},
		{"client_local_address", r.client_local_address},
		{"mode", ModeName(r.mode)},
		{"budget_ms", r.budget_ms},
		{"inject", r.inject},
		{"fidelity_strict", r.fidelity_strict},
	};
	if (r.fault != Fault::None) {
		j["fault"] = FaultName(r.fault);
	}
	return j;
}

bool ParseMoveRequest(const nlohmann::json &body, MoveRequest &out, std::string &error)
{
	if (!body.is_object()) {
		error = "the request is not an object";
		return false;
	}
	out.zone        = JsonString(body, "zone");
	out.zone_id     = static_cast<uint32_t>(JsonU64(body, "zone_id"));
	out.instance_id = static_cast<uint32_t>(JsonU64(body, "instance"));
	out.target      = JsonString(body, "target");
	out.address     = JsonString(body, "address");
	const uint64_t port = JsonU64(body, "state_port");
	out.client_address       = JsonString(body, "client_address");
	out.client_local_address = JsonString(body, "client_local_address");
	out.budget_ms   = static_cast<uint32_t>(std::min<uint64_t>(JsonU64(body, "budget_ms"), kMaxFreezeBudgetMs));
	out.inject      = JsonBool(body, "inject");
	out.fidelity_strict = JsonBool(body, "fidelity_strict");
	if (out.zone.empty()) {
		error = "no zone";
		return false;
	}
	if (out.target.empty() || out.address.empty()) {
		error = "no target host (or its address)";
		return false;
	}
	if (port == 0 || port > 65535) {
		error = "no state port (the target's resume port)";
		return false;
	}
	out.state_port = static_cast<uint16_t>(port);
	if (!ParseMode(JsonString(body, "mode"), out.mode)) {
		error = "unknown mode '" + JsonString(body, "mode") + "' (shadow or bytes)";
		return false;
	}
	if (!ParseFault(JsonString(body, "fault"), out.fault)) {
		error = "unknown fault '" + JsonString(body, "fault") + "'";
		return false;
	}
	return true;
}

nlohmann::json PrepareJson(const Prepare &p)
{
	nlohmann::json j = {
		{"op", op::kPrepare},
		{"zone", p.zone},
		{"zone_id", p.zone_id},
		{"instance", p.instance_id},
		{"is_static", p.is_static},
		{"epoch", p.epoch},
		{"source", p.source},
		{"source_holder", p.source_holder},
		{"source_holder_epoch", p.source_holder_epoch},
		{"mode", ModeName(p.mode)},
		{"fidelity_strict", p.fidelity_strict},
		{"move_leases", p.move_leases},
	};
	if (p.fault != Fault::None) {
		j["fault"] = FaultName(p.fault);
	}
	return j;
}

bool ParsePrepare(const nlohmann::json &body, Prepare &out, std::string &error)
{
	if (!body.is_object()) {
		error = "move.prepare is not an object";
		return false;
	}
	out.zone        = JsonString(body, "zone");
	out.zone_id     = static_cast<uint32_t>(JsonU64(body, "zone_id"));
	out.instance_id = static_cast<uint32_t>(JsonU64(body, "instance"));
	out.is_static   = JsonBool(body, "is_static", true);
	out.epoch       = JsonU64(body, "epoch");
	out.source      = JsonString(body, "source");
	out.source_holder       = JsonString(body, "source_holder");
	out.source_holder_epoch = JsonU64(body, "source_holder_epoch");
	out.fidelity_strict     = JsonBool(body, "fidelity_strict");
	out.move_leases         = JsonBool(body, "move_leases");
	if (out.zone.empty()) {
		error = "move.prepare without a zone";
		return false;
	}
	if (out.epoch == 0) {
		error = "move.prepare without the source's epoch";
		return false;
	}
	if (!ParseMode(JsonString(body, "mode"), out.mode)) {
		error = "move.prepare with an unknown mode";
		return false;
	}
	if (!ParseFault(JsonString(body, "fault"), out.fault)) {
		error = "move.prepare with an unknown fault";
		return false;
	}
	return true;
}

void Timings::Mark(const std::string &step, uint64_t ms)
{
	for (auto &s : m_steps) {
		if (s.first == step) {
			s.second = ms;
			return;
		}
	}
	m_steps.emplace_back(step, ms);
}

uint64_t Timings::Get(const std::string &step) const
{
	for (const auto &s : m_steps) {
		if (s.first == step) {
			return s.second;
		}
	}
	return 0;
}

bool Timings::Has(const std::string &step) const
{
	return std::any_of(m_steps.begin(), m_steps.end(), [&](const auto &s) { return s.first == step; });
}

nlohmann::json Timings::Json() const
{
	nlohmann::json j = nlohmann::json::object();
	for (const auto &s : m_steps) {
		j[s.first] = s.second;
	}
	return j;
}

std::string Timings::Line() const
{
	std::string o;
	for (const auto &s : m_steps) {
		if (!o.empty()) {
			o += ' ';
		}
		o += s.first + "=" + std::to_string(s.second) + "ms";
	}
	return o;
}

// ---------------------------------------------------------------------------------------------------------------------

const char *SourceStageName(SourceStage s)
{
	switch (s) {
		case SourceStage::Connecting: return "connecting";
		case SourceStage::Preparing: return "preparing";
		case SourceStage::Quiescing: return "quiescing";
		case SourceStage::Freezing: return "freezing";
		case SourceStage::Sent: return "sent";
		case SourceStage::Committed: return "committed";
		case SourceStage::Forwarding: return "forwarding";
		case SourceStage::Holding: return "holding";
		case SourceStage::Resuming: return "resuming";
		case SourceStage::Done: return "done";
		case SourceStage::Aborted: return "aborted";
	}
	return "unknown";
}

namespace {
constexpr uint64_t kConnectLimitMs  = 10000;
constexpr uint64_t kOwnerAckWaitMs  = 5000;  // no move.owner_ack: the source claims held anyway
constexpr uint64_t kForwardLimitMs  = 10000; // no end_forward from its zone thread: on to the hold
constexpr uint64_t kSentLimitSlackMs = 5000; // the zone's own deadline report is late
constexpr uint64_t kTargetAckWaitMs = 3000;  // world did not answer the target's claim: owner_ack anyway
constexpr uint64_t kResumeRetryMs   = 100;   // a fenced resume that could not be handed to the zone thread
} // namespace

SourceMove::SourceMove(uint32_t move_id, MoveRequest request, Prepare prepare, uint32_t budget_ms, uint32_t hold_s,
                       SourceIo &io)
	: m_id(move_id), m_request(std::move(request)), m_prepare(std::move(prepare)), m_budget_ms(budget_ms),
	  m_hold_s(hold_s), m_io(io)
{
}

void SourceMove::Start(uint64_t now_ms)
{
	m_start_ms = now_ms;
	m_step_ms  = now_ms;
	m_stage    = SourceStage::Connecting;
	m_io.Connect(m_request.address, m_request.state_port);
}

void SourceMove::OnLink(bool up, uint64_t now_ms)
{
	if (Ended()) {
		return;
	}
	m_link_up = up;
	if (up) {
		if (m_stage != SourceStage::Connecting) {
			return;
		}
		m_times.Mark("connect", Since(now_ms, m_step_ms));
		m_stage   = SourceStage::Preparing;
		m_step_ms = now_ms;
		m_io.Send(PrepareJson(m_prepare));
		if (m_prepare.mode == Mode::Shadow) {
			m_io.TakeFirst();
		}
		return;
	}
	if (!Committed()) {
		Abort("the state link to " + m_request.target + " was lost", now_ms, false);
		return;
	}
	// After step 5 the target owns the zone: nothing goes back. What the zone held is lost with the link (7.3: the
	// target's world gate lets world's own messages go at its timeout).
	if (m_stage == SourceStage::Committed) {
		m_stage   = SourceStage::Forwarding;
		m_step_ms = now_ms;
		m_io.ClaimHeld();
	}
}

void SourceMove::OnFirst(bool ok, const std::string &why, uint64_t bytes, uint64_t now_ms)
{
	if (Ended()) {
		return;
	}
	if (!ok) {
		Abort("the first full failed: " + why, now_ms, true);
		return;
	}
	m_first_bytes = bytes;
	m_times.Mark("first_take", Since(now_ms, m_step_ms));
}

void SourceMove::OnQuiesce(bool ok, bool busy, const std::string &why, uint64_t now_ms)
{
	if (Ended() || m_stage != SourceStage::Quiescing) {
		return;
	}
	if (busy) {
		if (Since(now_ms, m_step_ms) >= kQuiesceLimitMs) {
			Abort("step 0: still busy after " + std::to_string(kQuiesceLimitMs / 1000) + " s (" + why + ")", now_ms,
			      true);
			return;
		}
		m_quiesce_retry_ms = now_ms + kQuiesceRetryMs;
		return;
	}
	if (!ok) {
		Abort("step 0: " + why, now_ms, true);
		return;
	}
	m_times.Mark("quiesce", Since(now_ms, m_step_ms));
	m_stage     = SourceStage::Freezing;
	m_step_ms   = now_ms;
	m_freeze_ms = now_ms;
	m_frozen    = true; // paused at step 0's boundary (Quiesce), its resume fenced
	m_io.SendFinal(m_budget_ms);
}

void SourceMove::OnFinal(bool ok, const std::string &why, uint64_t bytes, uint32_t players, uint64_t now_ms)
{
	if (Ended() || m_stage != SourceStage::Freezing) {
		return;
	}
	if (!ok) {
		Abort("the final full failed: " + why, now_ms, true);
		return;
	}
	m_final_bytes = bytes;
	m_players     = players;
	m_times.Mark("take_final", Since(now_ms, m_step_ms));
	m_stage   = SourceStage::Sent;
	m_step_ms = now_ms;
}

void SourceMove::OnResumedByDeadline(uint64_t now_ms)
{
	if (Ended() || Committed()) {
		return;
	}
	m_frozen = false; // the zone passed its fence (E -> E+1 itself): the target's step 5 cannot succeed any more
	if (m_stage == SourceStage::Resuming) {
		EndAbort(now_ms);
		return;
	}
	Abort("the freeze budget (" + std::to_string(m_budget_ms) + " ms) ran out before the target committed", now_ms,
	      true);
}

void SourceMove::OnHeldByDeadline(uint64_t epoch, uint64_t now_ms)
{
	if (Ended() || Committed()) {
		return;
	}
	// the target took the epoch (the fence failed against it): its move.committed was lost, late, or the source had
	// decided to abort; the row decides, so the move goes on as committed
	Commit(epoch, now_ms);
}

void SourceMove::Commit(uint64_t epoch, uint64_t now_ms)
{
	m_epoch_new = epoch;
	m_commit_ms = now_ms;
	m_times.Mark("freeze_to_commit", Since(now_ms, m_freeze_ms));
	m_stage   = SourceStage::Committed;
	m_step_ms = now_ms;
	m_io.Hold(epoch); // (a hold the pause's deadline made already is held again: refused, harmless)
	if (!m_link_up) {
		m_stage = SourceStage::Forwarding;
		m_io.ClaimHeld();
	}
}

void SourceMove::OnMessage(const std::string &o, const nlohmann::json &body, uint64_t now_ms)
{
	if (Ended()) {
		return;
	}
	if (o == op::kPrepared) {
		if (m_stage != SourceStage::Preparing) {
			return;
		}
		if (!JsonBool(body, "ok")) {
			Abort("the target refused: " + JsonString(body, "reason"), now_ms, false);
			return;
		}
		m_times.Mark("prepare", Since(now_ms, m_step_ms));
		m_stage   = SourceStage::Quiescing;
		m_step_ms = now_ms;
		m_io.Quiesce(m_budget_ms);
	}
	else if (o == op::kReady) {
		m_ready = body;
		m_ready.erase("op");
	}
	else if (o == op::kCommitted) {
		if (Committed()) {
			return;
		}
		if (m_stage != SourceStage::Sent && m_stage != SourceStage::Freezing && m_stage != SourceStage::Resuming) {
			return; // (Resuming: the target took the zone; the fence fails against it, so this source holds)
		}
		Commit(JsonU64(body, "epoch"), now_ms);
	}
	else if (o == op::kOwnerAck) {
		if (m_stage != SourceStage::Committed) {
			return;
		}
		m_times.Mark("owner_ack", Since(now_ms, m_commit_ms));
		m_stage   = SourceStage::Forwarding;
		m_step_ms = now_ms;
		m_io.ClaimHeld();
	}
	else if (o == op::kRunning) {
		m_running = true;
		m_times.Mark("target_running", Since(now_ms, m_commit_ms));
	}
	else if (o == op::kAbort) {
		if (Committed()) {
			return; // after step 5 nothing goes back
		}
		Abort("the target aborted: " + JsonString(body, "reason"), now_ms, false);
	}
}

void SourceMove::OnForwardDone(uint64_t forwarded, uint64_t now_ms)
{
	if (Ended() || m_stage != SourceStage::Forwarding) {
		return;
	}
	m_forwarded       = true;
	m_forwarded_count = forwarded;
	m_times.Mark("forward", Since(now_ms, m_step_ms));
	EnterHolding(now_ms);
}

void SourceMove::EnterHolding(uint64_t now_ms)
{
	m_stage         = SourceStage::Holding;
	m_step_ms       = now_ms;
	m_hold_until_ms = now_ms + uint64_t(m_hold_s) * 1000;
	m_hold_max_ms   = now_ms + uint64_t(std::max<uint32_t>(m_hold_s, kSourceHoldMaxS)) * 1000;
	m_times.Mark("total", Since(now_ms, m_start_ms));
	if (!m_answered) {
		m_answered = true;
		m_io.Finish(Result(true, ""));
	}
}

void SourceMove::OnPlayersGone(uint64_t now_ms)
{
	if (m_players_gone) {
		return;
	}
	m_players_gone = true;
	if (Committed()) {
		m_times.Mark("players_out", Since(now_ms, m_commit_ms));
	}
}

void SourceMove::OnZoneGone(const std::string &why, uint64_t now_ms)
{
	if (Ended()) {
		return;
	}
	if (!Committed()) {
		m_frozen = false; // nothing to resume
		if (m_stage == SourceStage::Resuming) {
			EndAbort(now_ms);
			return;
		}
		Abort("the zone ended: " + why, now_ms, true);
		return;
	}
	m_times.Mark("hold", Since(now_ms, m_step_ms));
	if (!m_answered) {
		m_answered = true;
		m_io.Finish(Result(true, ""));
	}
	m_stage = SourceStage::Done;
}

void SourceMove::Tick(uint64_t now_ms)
{
	if (Ended()) {
		return;
	}
	switch (m_stage) {
		case SourceStage::Connecting:
			if (Since(now_ms, m_step_ms) >= kConnectLimitMs) {
				Abort("no state link to " + m_request.address + ":" + std::to_string(m_request.state_port), now_ms,
				      false);
			}
			break;
		case SourceStage::Preparing:
			if (Since(now_ms, m_step_ms) >= kPrepareLimitMs) {
				Abort("the target was not prepared in time", now_ms, true);
			}
			break;
		case SourceStage::Quiescing:
			if (m_quiesce_retry_ms != 0 && now_ms >= m_quiesce_retry_ms) {
				m_quiesce_retry_ms = 0;
				m_io.Quiesce(m_budget_ms);
			}
			break;
		case SourceStage::Freezing:
		case SourceStage::Sent:
			// the zone thread reports its pause deadline (OnResumedByDeadline / OnHeldByDeadline); this is the net
			if (Since(now_ms, m_freeze_ms) >= m_budget_ms + kSentLimitSlackMs) {
				Abort("no answer from the target within the freeze budget", now_ms, true);
			}
			break;
		case SourceStage::Committed:
			if (Since(now_ms, m_step_ms) >= kOwnerAckWaitMs) {
				m_stage   = SourceStage::Forwarding;
				m_step_ms = now_ms;
				m_io.ClaimHeld();
			}
			break;
		case SourceStage::Forwarding:
			if (Since(now_ms, m_step_ms) >= kForwardLimitMs) {
				m_times.Mark("forward", Since(now_ms, m_step_ms));
				EnterHolding(now_ms);
			}
			break;
		case SourceStage::Resuming:
			// no time limit: until the zone's fence answers, nobody knows who owns the zone (the zone stays frozen)
			if (m_resume_retry_ms != 0 && now_ms >= m_resume_retry_ms) {
				m_resume_retry_ms = m_io.Resume() ? 0 : now_ms + kResumeRetryMs;
			}
			break;
		case SourceStage::Holding:
			if (now_ms >= m_hold_until_ms && (m_players_gone || now_ms >= m_hold_max_ms)) {
				m_times.Mark("hold", Since(now_ms, m_step_ms));
				m_stage = SourceStage::Done;
				m_io.Stop();
			}
			break;
		default: break;
	}
}

void SourceMove::Abort(const std::string &reason, uint64_t now_ms, bool tell_target)
{
	if (m_stage == SourceStage::Resuming) {
		return; // decided already: the zone's fence answers
	}
	m_abort_reason = reason;
	if (tell_target && m_link_up) {
		m_io.Send({{"op", op::kAbort}, {"reason", reason}});
	}
	if (m_frozen) {
		// the final may be on the target: the zone resumes only through its fence, and the row says who won
		m_stage            = SourceStage::Resuming;
		m_step_ms          = now_ms;
		m_resume_retry_ms  = m_io.Resume() ? 0 : now_ms + kResumeRetryMs;
		return;
	}
	if (m_stage == SourceStage::Quiescing) {
		m_io.Resume(); // a step 0 in flight may pause the zone: it ends at once (no final went: no fence needed)
	}
	EndAbort(now_ms);
}

void SourceMove::EndAbort(uint64_t now_ms)
{
	m_frozen = false;
	m_times.Mark("total", Since(now_ms, m_start_ms));
	m_stage = SourceStage::Aborted;
	m_io.Detach();
	if (!m_answered) {
		m_answered = true;
		m_io.Finish(Result(false, m_abort_reason));
	}
}

nlohmann::json SourceMove::Result(bool ok, const std::string &reason) const
{
	nlohmann::json j = {
		{"ok", ok},
		{"move_id", m_id},
		{"zone", m_request.zone},
		{"instance", m_request.instance_id},
		{"source", m_prepare.source},
		{"target", m_request.target},
		{"mode", ModeName(m_request.mode)},
		{"budget_ms", m_budget_ms},
		{"stage", SourceStageName(m_stage)},
		{"timings", m_times.Json()},
		{"first_bytes", m_first_bytes},
		{"final_bytes", m_final_bytes},
		{"players", m_players},
	};
	if (!ok) {
		j["reason"] = reason;
		j["on"]     = "source"; // the zone stays where it was
	}
	else {
		j["on"]        = "target";
		j["epoch"]     = m_epoch_new;
		j["freeze_ms"] = m_times.Get("freeze_to_commit");
		j["hold_s"]    = m_hold_s;
		j["forwarded"] = m_forwarded_count;
	}
	if (!m_ready.is_null()) {
		j["target_ready"] = m_ready;
	}
	return j;
}

// ---------------------------------------------------------------------------------------------------------------------

const char *TargetStageName(TargetStage s)
{
	switch (s) {
		case TargetStage::Starting: return "starting";
		case TargetStage::Loading: return "loading";
		case TargetStage::Prepared: return "prepared";
		case TargetStage::Applying: return "applying";
		case TargetStage::Committing: return "committing";
		case TargetStage::Running: return "running";
		case TargetStage::Done: return "done";
		case TargetStage::Aborted: return "aborted";
	}
	return "unknown";
}

TargetMove::TargetMove(uint32_t move_id, Prepare prepare, TargetIo &io)
	: m_id(move_id), m_prepare(std::move(prepare)), m_io(io)
{
}

void TargetMove::Start(uint64_t now_ms)
{
	m_start_ms = now_ms;
	m_step_ms  = now_ms;
	m_stage    = TargetStage::Starting;
	m_io.StartShadow(m_prepare);
}

void TargetMove::OnShadowStarted(bool ok, const std::string &why, uint64_t now_ms)
{
	if (Ended() || m_stage != TargetStage::Starting) {
		return;
	}
	if (!ok) {
		Abort("the shadow zone did not start: " + why, now_ms, true);
		return;
	}
	m_times.Mark("shadow_boot", Since(now_ms, m_step_ms));
	m_step_ms = now_ms;
	if (m_prepare.mode == Mode::Shadow) {
		m_stage = TargetStage::Loading;
		if (m_pending_first) {
			std::string blob = std::move(*m_pending_first);
			m_pending_first.reset();
			m_io.Apply(std::move(blob), false);
		}
		return;
	}
	m_stage = TargetStage::Prepared;
	m_io.Send({{"op", op::kPrepared}, {"ok", true}, {"mode", ModeName(m_prepare.mode)}});
}

void TargetMove::OnMessage(const std::string &o, const nlohmann::json &body, uint64_t now_ms)
{
	if (Ended()) {
		return;
	}
	if (o == op::kState) {
		const std::string phase = JsonString(body, "phase");
		if (phase == "final") {
			m_final_announced        = true;
			m_deadline_left_ms       = JsonU64(body, "deadline_left_ms");
			m_retention_remaining_ms = static_cast<uint32_t>(
				std::min<uint64_t>(JsonU64(body, "retention_remaining_ms"), UINT32_MAX));
			m_final_at_ms            = now_ms;
		}
		else {
			m_final_announced = false;
		}
	}
	else if (o == op::kEndForward) {
		if (Committed() && !m_end_forward) {
			m_end_forward = true;
			m_times.Mark("forward", Since(now_ms, m_run_ms));
			m_io.EndForward();
			Finish(now_ms);
		}
	}
	else if (o == op::kAbort) {
		if (m_stage == TargetStage::Committing) {
			// the take was asked for: the row decides. Taken: this zone owns it (the source's fence fails, it holds);
			// not taken: OnCommitted aborts.
			m_times.Mark("abort_ignored", Since(now_ms, m_step_ms));
			return;
		}
		if (!Committed()) {
			Abort("the source aborted: " + JsonString(body, "reason"), now_ms, false);
		}
	}
}

void TargetMove::OnState(std::string blob, uint64_t now_ms)
{
	if (Ended()) {
		return;
	}
	if (!m_final_announced) {
		if (m_stage == TargetStage::Starting) {
			m_pending_first = std::move(blob);
		}
		else if (m_stage == TargetStage::Loading) {
			m_io.Apply(std::move(blob), false);
		}
		return;
	}
	m_final_announced = false;
	if (m_stage != TargetStage::Prepared) {
		Abort(std::string("the final state came while ") + TargetStageName(m_stage), now_ms, true);
		return;
	}
	if (m_prepare.fault == Fault::RefuseFormat) {
		Abort("the final state's format is unknown here (fault refuse_format)", now_ms, true);
		return;
	}
	m_stage   = TargetStage::Applying;
	m_step_ms = now_ms;
	m_io.Apply(std::move(blob), true);
}

void TargetMove::OnApplied(bool ok, const std::string &why, uint64_t digest, bool fidelity_ok,
                           const std::string &fidelity, uint64_t apply_ms, uint64_t now_ms)
{
	if (Ended()) {
		return;
	}
	if (m_stage == TargetStage::Loading) {
		if (!ok) {
			Abort("the first full was refused: " + why, now_ms, true);
			return;
		}
		m_times.Mark("first_apply", apply_ms);
		m_stage   = TargetStage::Prepared;
		m_step_ms = now_ms;
		m_io.Send({{"op", op::kPrepared}, {"ok", true}, {"mode", ModeName(m_prepare.mode)}, {"first_digest", digest}});
		return;
	}
	if (m_stage != TargetStage::Applying) {
		return;
	}
	if (!ok) {
		Abort("the final state was refused: " + why, now_ms, true);
		return;
	}
	if (m_prepare.fault == Fault::DigestMismatch) {
		Abort("the state digest does not match (fault digest_mismatch)", now_ms, true);
		return;
	}
	if (!fidelity_ok && m_prepare.fidelity_strict) {
		Abort("the zone's sections differ after the load: " + fidelity, now_ms, true);
		return;
	}
	m_times.Mark("apply_final", apply_ms);
	const uint64_t used = Since(now_ms, m_final_at_ms);
	if (m_deadline_left_ms != 0 && used + kCommitMarginMs > m_deadline_left_ms) {
		Abort("too little of the freeze budget left to commit (" + std::to_string(m_deadline_left_ms) + " ms, " +
		          std::to_string(used) + " used)",
		      now_ms, true);
		return;
	}
	m_io.Send({{"op", op::kReady},
	           {"ok", true},
	           {"digest", digest},
	           {"apply_ms", apply_ms},
	           {"fidelity_ok", fidelity_ok},
	           {"fidelity", fidelity}});
	m_stage   = TargetStage::Committing;
	m_step_ms = now_ms;
	m_io.Commit(m_prepare.epoch);
}

void TargetMove::OnCommitted(bool ok, const std::string &why, uint64_t epoch, uint64_t now_ms)
{
	if (Ended() || m_stage != TargetStage::Committing) {
		return;
	}
	if (!ok) {
		Abort("step 5: the epoch take failed: " + why, now_ms, true);
		return;
	}
	m_epoch_new = epoch;
	m_times.Mark("commit", Since(now_ms, m_step_ms));
	m_io.Send({{"op", op::kCommitted}, {"epoch", epoch}});
	m_stage   = TargetStage::Running;
	m_run_ms  = now_ms;
	if (m_retention_remaining_ms != 0) {
		m_io.ApplyRetention(m_retention_remaining_ms);
	}
	m_io.Run();
	while (!m_early_forwards.empty()) {
		auto f = std::move(m_early_forwards.front());
		m_early_forwards.pop_front();
		++m_forwards;
		m_io.Forward(f.first, std::move(f.second));
	}
	m_io.Send({{"op", op::kRunning}});
	if (!m_link_up) {
		m_end_forward = true;
		m_io.EndForward();
		Finish(now_ms);
	}
}

void TargetMove::SendOwnerAck(uint64_t now_ms)
{
	if (m_ack_sent) {
		return;
	}
	m_ack_sent = true;
	m_times.Mark("owner_ack", Since(now_ms, m_run_ms));
	if (m_link_up) {
		m_io.Send({{"op", op::kOwnerAck}, {"accepted", m_owner_accepted}});
	}
}

void TargetMove::OnOwnerAccepted(uint64_t now_ms)
{
	if (!Committed()) {
		return;
	}
	m_owner_accepted = true;
	SendOwnerAck(now_ms);
}

void TargetMove::OnForward(uint16_t opcode, std::string message, uint64_t now_ms)
{
	(void) now_ms;
	if (m_stage == TargetStage::Aborted) {
		return;
	}
	if (m_stage == TargetStage::Running || m_stage == TargetStage::Done) {
		++m_forwards;
		m_io.Forward(opcode, std::move(message));
		return;
	}
	m_early_forwards.emplace_back(opcode, std::move(message));
}

void TargetMove::OnLink(bool up, uint64_t now_ms)
{
	m_link_up = up;
	if (up || Ended()) {
		return;
	}
	if (m_stage == TargetStage::Committing) {
		return; // the take's result decides (OnCommitted sees the link down)
	}
	if (!Committed()) {
		Abort("the state link from " + m_prepare.source + " was lost", now_ms, false);
		return;
	}
	if (!m_end_forward) {
		m_end_forward = true;
		m_io.EndForward();
	}
	Finish(now_ms);
}

void TargetMove::OnZoneGone(const std::string &why, uint64_t now_ms)
{
	if (Ended()) {
		return;
	}
	if (!Committed()) {
		Abort("the shadow zone ended: " + why, now_ms, true);
		return;
	}
	m_stage = TargetStage::Done; // a crash on the target after step 5 (zone-state.md 7.4): section 9's takeover
	m_io.Finished(Result(false, "the zone ended after the commit: " + why));
}

void TargetMove::Tick(uint64_t now_ms)
{
	if (Ended()) {
		return;
	}
	switch (m_stage) {
		case TargetStage::Starting:
		case TargetStage::Loading:
		case TargetStage::Prepared:
			if (Since(now_ms, m_start_ms) >= kPrepareLimitMs) {
				Abort(std::string("no final state in time (") + TargetStageName(m_stage) + ")", now_ms, true);
			}
			break;
		case TargetStage::Running:
			if (!m_ack_sent && Since(now_ms, m_run_ms) >= kTargetAckWaitMs) {
				SendOwnerAck(now_ms);
			}
			if (!m_end_forward && Since(now_ms, m_run_ms) >= kForwardWaitMs) {
				m_end_forward = true;
				m_times.Mark("forward", Since(now_ms, m_run_ms));
				m_io.EndForward();
				Finish(now_ms);
			}
			break;
		default: break;
	}
}

void TargetMove::Abort(const std::string &reason, uint64_t now_ms, bool tell_source)
{
	if (tell_source && m_link_up) {
		m_io.Send({{"op", op::kAbort}, {"reason", reason}});
	}
	if (!Committed()) {
		m_io.StopShadow();
	}
	m_times.Mark("total", Since(now_ms, m_start_ms));
	m_stage = TargetStage::Aborted;
	m_io.Finished(Result(false, reason));
}

void TargetMove::Finish(uint64_t now_ms)
{
	if (Ended()) {
		return;
	}
	if (!m_ack_sent) {
		SendOwnerAck(now_ms);
	}
	m_times.Mark("total", Since(now_ms, m_start_ms));
	m_stage = TargetStage::Done;
	m_io.Finished(Result(true, ""));
}

nlohmann::json TargetMove::Result(bool ok, const std::string &reason) const
{
	nlohmann::json j = {
		{"ok", ok},
		{"move_id", m_id},
		{"zone", m_prepare.zone},
		{"instance", m_prepare.instance_id},
		{"source", m_prepare.source},
		{"mode", ModeName(m_prepare.mode)},
		{"epoch", m_epoch_new},
		{"forwards", m_forwards},
		{"timings", m_times.Json()},
	};
	if (!ok) {
		j["reason"] = reason;
	}
	return j;
}

// ---------------------------------------------------------------------------------------------------------------------

bool operator<(const ParkedRef &a, const ParkedRef &b)
{
	if (a.character_id != b.character_id) {
		return a.character_id < b.character_id;
	}
	return a.uid < b.uid;
}

const char *ParkKindName(ParkKind k)
{
	switch (k) {
		case ParkKind::Hate: return "hate";
		case ParkKind::Feign: return "feign";
		case ParkKind::Target: return "target";
		case ParkKind::Caster: return "caster";
	}
	return "unknown";
}

void ParkedRefs::Clear()
{
	m_items.clear();
	m_hold.clear();
}

void ParkedRefs::Park(Parked p, uint64_t until_ms)
{
	if (p.who.character_id == 0 && p.who.uid == 0) {
		return; // nobody to wait for
	}
	m_items.push_back(Item{std::move(p), until_ms});
	Recount();
}

void ParkedRefs::Recount()
{
	m_hold.clear();
	for (const auto &i : m_items) {
		if (i.p.kind == ParkKind::Hate) {
			++m_hold[i.p.npc_uid];
		}
	}
}

std::vector<Parked> ParkedRefs::TakeCharacter(uint32_t character_id)
{
	std::vector<Parked> out;
	if (character_id == 0) {
		return out;
	}
	auto it = std::stable_partition(m_items.begin(), m_items.end(),
	                                [&](const Item &i) { return i.p.who.character_id != character_id; });
	for (auto j = it; j != m_items.end(); ++j) {
		out.push_back(j->p);
	}
	m_items.erase(it, m_items.end());
	Recount();
	return out;
}

std::vector<Parked> ParkedRefs::TakeUid(uint64_t uid)
{
	std::vector<Parked> out;
	if (uid == 0) {
		return out;
	}
	auto it = std::stable_partition(m_items.begin(), m_items.end(), [&](const Item &i) {
		return !(i.p.who.character_id == 0 && i.p.who.uid == uid);
	});
	for (auto j = it; j != m_items.end(); ++j) {
		out.push_back(j->p);
	}
	m_items.erase(it, m_items.end());
	Recount();
	return out;
}

std::vector<Parked> ParkedRefs::Expire(uint64_t now_ms)
{
	std::vector<Parked> out;
	auto it = std::stable_partition(m_items.begin(), m_items.end(), [&](const Item &i) { return i.until_ms > now_ms; });
	for (auto j = it; j != m_items.end(); ++j) {
		out.push_back(j->p);
	}
	if (it != m_items.end()) {
		m_items.erase(it, m_items.end());
		Recount();
	}
	return out;
}

std::set<uint32_t> ParkedRefs::Characters() const
{
	std::set<uint32_t> out;
	for (const auto &i : m_items) {
		if (i.p.who.character_id != 0) {
			out.insert(i.p.who.character_id);
		}
	}
	return out;
}

// ---------------------------------------------------------------------------------------------------------------------

namespace {
constexpr uint16_t kOpChannelMessage = 0x0002; // ServerOP_ChannelMessage
constexpr uint16_t kOpCZSignal       = 0x4506; // ServerOP_CZSignal
constexpr size_t   kNameLen          = 64;
constexpr uint8_t  kCZCharacter      = 0;
constexpr uint8_t  kCZClientName     = 5;
} // namespace

ForwardAim AimOf(uint16_t opcode, std::string_view message)
{
	ForwardAim aim;
	if (opcode == kOpChannelMessage) {
		// ServerChannelMessage_Struct: deliverto[64] first; a tell names who it is for
		if (message.size() >= kNameLen) {
			aim.name = BoundedString(message.data(), kNameLen);
		}
	}
	else if (opcode == kOpCZSignal) {
		// CZSignal_Struct (packed): u8 update_type, i32 update_identifier, i32 signal_id, char client_name[64]
		if (message.size() >= 1 + 4 + 4) {
			const auto type = static_cast<uint8_t>(message[0]);
			if (type == kCZCharacter) {
				aim.character_id = GetU32(message, 1);
			}
			else if (type == kCZClientName && message.size() >= 9 + kNameLen) {
				aim.name = BoundedString(message.data() + 9, kNameLen);
			}
		}
	}
	return aim;
}

bool PlayerFreeSection(uint16_t section)
{
	switch (section) {
		case 2:  // content
		case 4:  // spawns
		case 9:  // corpses
		case 10: // doors
		case 11: // objects
			return true;
		default: return false;
	}
}

std::string FidelityDiff(const std::map<uint16_t, uint64_t> &sent, const std::map<uint16_t, uint64_t> &now)
{
	std::string o;
	std::set<uint16_t> ids;
	for (const auto &s : sent) {
		ids.insert(s.first);
	}
	for (const auto &s : now) {
		ids.insert(s.first);
	}
	for (uint16_t id : ids) {
		if (!PlayerFreeSection(id)) {
			continue;
		}
		auto a = sent.find(id);
		auto b = now.find(id);
		const uint64_t da = a == sent.end() ? 0 : a->second;
		const uint64_t db = b == now.end() ? 0 : b->second;
		if (da != db) {
			if (!o.empty()) {
				o += ',';
			}
			o += std::to_string(id);
		}
	}
	return o;
}

} // namespace hs::zone_move
