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
#include "zone/zone_move_host.h"

#include "common/eqemu_logsys.h"
#include "common/hs_tick_page.h"
#include "common/rulesys.h"
#include "zone/zone.h"
#include "zone/zone_globals.h"
#include "zone/zone_move.h"
#include "zone/zone_owner.h"
#include "zone/zone_thread_runner.h"

#include "fmt/format.h"

#include <algorithm>
#include <atomic>
#include <uv.h>

namespace hs::zonehost {

namespace zm  = hs::zone_move;
namespace zmz = hs::zone_move_z;
namespace zt  = hs::zone_thread;

struct MoveHost::Queue {
	std::mutex                         mutex;
	std::vector<std::function<void()>> fns;
	std::function<void()>              wake;

	void Post(std::function<void()> fn)
	{
		{
			std::lock_guard<std::mutex> lock(mutex);
			fns.push_back(std::move(fn));
		}
		if (wake) {
			wake();
		}
	}
	std::vector<std::function<void()>> Take()
	{
		std::lock_guard<std::mutex>        lock(mutex);
		std::vector<std::function<void()>> out;
		out.swap(fns);
		return out;
	}
};

namespace {

uint64_t NowMs() { return hs::tickpage::MonotonicMs(); }

uint32_t Budget(uint32_t asked)
{
	const uint32_t rule = static_cast<uint32_t>(std::clamp(RuleI(ZoneState, MoveFreezeBudgetMS), 100, 10000));
	return asked ? std::clamp<uint32_t>(asked, 100, zm::kMaxFreezeBudgetMs) : rule;
}

// Runs fn on the zone thread of `spec` at its next boundary. False when the zone is not there or its inbox is full.
bool Exec(Driver &driver, const ZoneSpec &spec, std::function<void()> fn)
{
	auto *runner = driver.Find(spec);
	if (!runner) {
		return false;
	}
	return runner->Exec([fn = std::move(fn)] {
		fn();
		return std::string();
	}) != 0;
}

bool Command(Driver &driver, const ZoneSpec &spec, zt::Command c)
{
	auto *runner = driver.Find(spec);
	return runner && runner->Post(std::move(c));
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------------
// The source

struct MoveHost::Source : zm::SourceIo {
	MoveHost                          *host = nullptr;
	uint32_t                           id   = 0;
	ZoneSpec                           spec;
	std::shared_ptr<std::atomic<uint32_t>> conn = std::make_shared<std::atomic<uint32_t>>(0);
	zmz::ChannelPtr                    ch;
	Reply                              reply;
	bool                               inject = false;
	uint64_t                           epoch_new = 0;
	bool                               stop_sent = false;
	std::unique_ptr<zm::SourceMove>    m;

	void Connect(const std::string &address, uint16_t port) override
	{
		conn->store(host->m_link.Connect(address, port));
	}
	void Send(const nlohmann::json &control) override
	{
		host->m_link.Send(conn->load(), zm::ControlFrame(id, control));
	}
	void Run(std::function<void()> fn, const char *what)
	{
		if (!Exec(host->m_driver, spec, std::move(fn))) {
			LogWarning("[host] Move [{}] of [{}]: {} could not be handed to the zone thread", id, spec.Text(), what);
		}
	}
	void TakeFirst() override
	{
		auto q = host->m_queue;
		auto c = ch;
		const uint32_t mid = id;
		MoveHost *h = host;
		Run([q, c, mid, h] {
			zmz::Attach(c);
			const auto r = zmz::SendFirst();
			q->Post([h, mid, r] {
				if (auto *s = h->SourceById(mid)) {
					s->m->OnFirst(r.ok, r.why, r.bytes, NowMs());
				}
			});
		}, "the first full");
	}
	void Quiesce(uint32_t budget_ms) override
	{
		auto q = host->m_queue;
		auto c = ch;
		const uint32_t mid = id;
		MoveHost *h = host;
		Run([q, c, mid, h, budget_ms] {
			zmz::Attach(c);
			const auto r = zmz::Quiesce(budget_ms); // step 0 and, at the same boundary, the pause
			q->Post([h, mid, r] {
				if (auto *s = h->SourceById(mid)) {
					s->m->OnQuiesce(r.ok, r.busy, r.why, NowMs());
				}
			});
		}, "step 0");
	}
	void SendFinal(uint32_t budget_ms) override
	{
		auto q = host->m_queue;
		const uint32_t mid = id;
		MoveHost *h = host;
		const bool inj = inject;
		Run([q, mid, h, budget_ms, inj] {
			const auto r = zmz::SendFinal(budget_ms, inj);
			q->Post([h, mid, r] {
				if (auto *s = h->SourceById(mid)) {
					s->m->OnFinal(r.ok, r.why, r.bytes, r.players, NowMs());
				}
			});
		}, "the final full");
	}
	bool Resume() override
	{
		// the pause's deadline now: the runner's owner check fences (ZoneOwner::FenceOnResume) and reports the zone
		// resumed (OnResumedByDeadline) or held (OnHeldByDeadline). A plain Resume command would skip the fence.
		if (!Command(host->m_driver, spec, zt::Command::MakePause(1))) {
			LogWarning("[host] Move [{}] of [{}]: the fenced resume could not be handed to the zone thread", id,
				spec.Text());
			return false;
		}
		return true;
	}
	void Detach() override
	{
		Run([] { zmz::Detach(); }, "the detach");
	}
	void Hold(uint64_t epoch) override
	{
		epoch_new = epoch;
		Command(host->m_driver, spec, zt::Command::MakeHold(epoch));
		Run([epoch] { zmz::BeginMoveOut(epoch); }, "the move-out");
	}
	void ClaimHeld() override
	{
		const uint64_t epoch = epoch_new;
		Run([epoch] { zmz::ClaimHeld(epoch); }, "the held claim");
	}
	void Stop() override
	{
		std::string why;
		if (!host->m_driver.Stop(spec, zt::StopKind::MovedOut, &why)) {
			LogWarning("[host] Move [{}]: the held source [{}] did not stop: {}", id, spec.Text(), why);
		}
		stop_sent = true;
	}
	void Finish(const nlohmann::json &result) override
	{
		const bool ok = result.value("ok", false);
		LogInfo("[host] Move [{}] of [{}] to [{}]: {} ({})", id, spec.Text(), m->Request().target,
			ok ? "committed" : "aborted: " + result.value("reason", std::string()), m->Times().Line());
		if (reply) {
			// hs-control drops a reply with no "op" string (the source's result carries none; wave 14 live run:
			// every move answered 504 unanswered)
			nlohmann::json out = result;
			if (!out.is_object()) {
				out = nlohmann::json::object();
			}
			if (!out.contains("op") || !out["op"].is_string()) {
				out["op"] = zm::op::kZoneMove;
			}
			reply(out, ok ? hs::hosts::Status::Ok : hs::hosts::Status::Failed);
			reply = nullptr;
		}
	}
};

// ---------------------------------------------------------------------------------------------------------------------
// The target

struct MoveHost::Target : zm::TargetIo {
	MoveHost                        *host = nullptr;
	uint32_t                         id   = 0; // the source's move id
	uint32_t                         local = 0; // this host's id for it
	uint32_t                         conn = 0;
	ZoneSpec                         spec;
	zmz::ChannelPtr                  ch;
	bool                             started_zone = false;
	std::vector<std::pair<uint16_t, std::string>> forwards; // flushed by Pump, one Exec for all
	std::unique_ptr<zm::TargetMove>  m;

	void Run(std::function<void()> fn, const char *what)
	{
		if (!Exec(host->m_driver, spec, std::move(fn))) {
			LogWarning("[host] Move [{}] of [{}] (target): {} could not be handed to the zone thread", id, spec.Text(),
				what);
		}
	}
	void Flush()
	{
		if (forwards.empty()) {
			return;
		}
		auto batch = std::make_shared<std::vector<std::pair<uint16_t, std::string>>>(std::move(forwards));
		forwards.clear();
		Run([batch] {
			for (auto &[op, bytes] : *batch) {
				zmz::Forward(op, bytes);
			}
		}, "the forwarded messages");
	}
	void Send(const nlohmann::json &control) override
	{
		host->m_link.Send(conn, zm::ControlFrame(id, control));
	}
	void StartShadow(const zm::Prepare &p) override
	{
		spec.name      = p.zone;
		spec.instance  = p.instance_id;
		spec.is_static = p.is_static;
		spec.shadow    = true;
		std::string why;
		if (!host->m_driver.Start(spec, &why)) {
			m->OnShadowStarted(false, why, NowMs());
			return;
		}
		if (host->on_start) {
			host->on_start(spec, p.zone_id);
		}
		started_zone = true;
	}
	void Apply(std::string blob, bool final_state) override
	{
		auto q = host->m_queue;
		const uint32_t mid = local;
		MoveHost *h = host;
		auto b = std::make_shared<std::string>(std::move(blob));
		Run([q, mid, h, b, final_state] {
			const auto r = zmz::Apply(*b, final_state);
			q->Post([h, mid, r] {
				if (auto *t = h->TargetById(mid)) {
					t->m->OnApplied(r.ok, r.why, r.digest, r.fidelity_ok, r.fidelity, r.apply_ms, NowMs());
				}
			});
		}, final_state ? "the final apply" : "the first apply");
	}
	void Commit(uint64_t expected_epoch) override
	{
		auto q = host->m_queue;
		const uint32_t mid = local;
		MoveHost *h = host;
		Run([q, mid, h, expected_epoch] {
			const auto r = zmz::Commit(expected_epoch);
			q->Post([h, mid, r] {
				if (auto *t = h->TargetById(mid)) {
					t->m->OnCommitted(r.ok, r.why, r.epoch, NowMs());
				}
			});
		}, "the commit");
	}
	void ApplyRetention(uint32_t remaining_ms) override
	{
		Run([remaining_ms] { zmz::ApplyRetention(remaining_ms); }, "the control retention");
	}
	void Run() override
	{
		Command(host->m_driver, spec, zt::Command::MakeResume());
	}
	void Forward(uint16_t opcode, std::string message) override
	{
		forwards.emplace_back(opcode, std::move(message));
	}
	void EndForward() override
	{
		Flush();
		Run([] { zmz::EndForward(); }, "the end of forward");
	}
	void StopShadow() override
	{
		if (!started_zone) {
			return;
		}
		std::string why;
		if (!host->m_driver.Stop(spec, zt::StopKind::Abandon, &why)) {
			LogWarning("[host] Move [{}]: the shadow [{}] did not stop: {}", id, spec.Text(), why);
		}
	}
	void Finished(const nlohmann::json &result) override
	{
		LogInfo("[host] Move [{}] of [{}] from [{}] (target): {} ({})", id, spec.Text(), m->Prep().source,
			result.value("ok", false) ? "running here" : "ended: " + result.value("reason", std::string()),
			m->Times().Line());
	}
};

// ---------------------------------------------------------------------------------------------------------------------

MoveHost::MoveHost(Driver &driver, ZoneStateLink &link, std::string host)
	: m_driver(driver), m_link(link), m_host(std::move(host)), m_queue(std::make_shared<Queue>())
{
	m_queue->wake = [&driver] { driver.Notify(); };
	m_next_id     = (static_cast<uint32_t>(uv_os_getpid()) & 0xFFFF) << 16 | 1;
}

MoveHost::~MoveHost() = default;

MoveHost::Source *MoveHost::FindSource(uint32_t conn)
{
	for (auto &s : m_sources) {
		if (s->conn->load() == conn) {
			return s.get();
		}
	}
	return nullptr;
}

MoveHost::Source *MoveHost::SourceById(uint32_t id)
{
	for (auto &s : m_sources) {
		if (s->id == id) {
			return s.get();
		}
	}
	return nullptr;
}

MoveHost::Target *MoveHost::FindTarget(uint32_t conn, uint32_t move_id)
{
	for (auto &t : m_targets) {
		if (t->conn == conn && t->id == move_id) {
			return t.get();
		}
	}
	return nullptr;
}

MoveHost::Target *MoveHost::TargetById(uint32_t id)
{
	for (auto &t : m_targets) {
		if (t->local == id) {
			return t.get();
		}
	}
	return nullptr;
}

void MoveHost::OnRequest(const nlohmann::json &body, Reply reply)
{
	zm::MoveRequest r;
	std::string     error;
	const auto refuse = [&reply](const std::string &why) {
		reply({{"op", zm::op::kZoneMove}, {"ok", false}, {"reason", why}, {"on", "source"}},
			hs::hosts::Status::Refused);
	};
	if (!zm::ParseMoveRequest(body, r, error)) {
		refuse(error);
		return;
	}
	if ((r.fault != zm::Fault::None || r.inject) && !RuleB(ZoneState, AllowFaultCommands)) {
		refuse("fault and inject need ZoneState:AllowFaultCommands (test servers)");
		return;
	}
	if (r.target == m_host) {
		refuse("the target is this host");
		return;
	}
	ZoneSpec spec;
	bool     found = false;
	for (const auto &z : m_driver.Zones()) {
		if (z.spec.name == r.zone && z.spec.instance == r.instance_id) {
			if (z.state != ZoneState::Running) {
				refuse(std::string("the zone is ") + ZoneStateName(z.state));
				return;
			}
			spec  = z.spec;
			found = true;
		}
	}
	if (!found) {
		refuse("the zone does not run on this host");
		return;
	}
	for (const auto &s : m_sources) {
		if (s->spec == spec && !s->m->Ended()) {
			refuse("the zone is moving already");
			return;
		}
	}
	for (const auto &t : m_targets) {
		if (t->spec == spec && !t->m->Ended()) {
			refuse("the zone is arriving here (a move into this host)");
			return;
		}
	}
	// the zone's epoch and id, read on its own thread; the move starts back on the host thread
	auto q = m_queue;
	MoveHost *h = this;
	auto shared_reply = std::make_shared<Reply>(std::move(reply));
	const bool handed = Exec(m_driver, spec, [q, h, r, spec, shared_reply] {
		const uint64_t epoch   = ZoneOwner::Epoch();
		const uint32_t zone_id = zone ? zone->GetZoneID() : 0;
		q->Post([h, r, spec, shared_reply, epoch, zone_id] {
			h->StartSource(r, std::move(*shared_reply), spec, epoch, zone_id, NowMs());
		});
	});
	if (!handed) {
		(*shared_reply)({{"op", zm::op::kZoneMove}, {"ok", false}, {"reason", "the zone thread is busy"}},
			hs::hosts::Status::Refused);
	}
}

void MoveHost::StartSource(zm::MoveRequest request, Reply reply, const ZoneSpec &spec, uint64_t epoch,
	uint32_t zone_id, uint64_t now_ms)
{
	if (epoch == 0) {
		reply({{"op", zm::op::kZoneMove}, {"ok", false}, {"on", "source"},
		       {"reason", "the zone holds no epoch (it took none at boot: Hailstorm:UnitMode, zone-state.md 9.2)"}},
			hs::hosts::Status::Refused);
		return;
	}
	auto s    = std::make_unique<Source>();
	s->host   = this;
	s->id     = m_next_id++;
	s->spec   = spec;
	s->reply  = std::move(reply);
	s->inject = request.inject;

	zm::Prepare p;
	p.zone            = spec.name;
	p.zone_id         = zone_id;
	p.instance_id     = spec.instance;
	p.is_static       = spec.is_static;
	p.epoch           = epoch;
	p.source          = m_host;
	p.mode            = request.mode;
	p.fault           = request.fault;
	p.fidelity_strict = request.fidelity_strict;
	p.move_leases     = false; // the loading-screen move (7.6): the leases go through transit at each zone change

	auto ch     = std::make_shared<zmz::Channel>();
	ch->move_id = s->id;
	ch->source  = true;
	auto conn   = s->conn;
	ZoneStateLink *link = &m_link;
	ch->send    = [link, conn](std::string frame) { link->Send(conn->load(), std::move(frame)); };
	auto q      = m_queue;
	ch->to_host = [q](std::function<void()> fn) { q->Post(std::move(fn)); };
	const uint32_t mid = s->id;
	ch->forward_done = [this, mid](uint64 n) {
		if (auto *src = SourceById(mid)) {
			src->m->OnForwardDone(n, NowMs());
		}
	};
	ch->players_gone = [this, mid] {
		if (auto *src = SourceById(mid)) {
			src->m->OnPlayersGone(NowMs());
		}
	};
	// C5-5: where the moved clients say hello (the target's resume endpoint: the state link's port, over UDP)
	ch->client_address       = request.client_address;
	ch->client_local_address = request.client_local_address;
	ch->resume_port          = request.state_port;
	s->ch = ch;

	const uint32_t budget = Budget(request.budget_ms);
	const uint32_t hold_s = static_cast<uint32_t>(std::max(0, RuleI(ZoneState, SourceHoldSeconds)));
	LogInfo("[host] Move [{}]: [{}] to host [{}] at [{}:{}], mode [{}], epoch [{}], freeze budget [{}] ms{}{}", s->id,
		spec.Text(), request.target, request.address, request.state_port, zm::ModeName(request.mode), epoch, budget,
		request.fault != zm::Fault::None ? fmt::format(", fault [{}]", zm::FaultName(request.fault)) : "",
		request.inject ? ", inject" : "");
	s->m = std::make_unique<zm::SourceMove>(s->id, request, p, budget, hold_s, *s);
	Source *raw = s.get();
	m_sources.push_back(std::move(s));
	raw->m->Start(now_ms);
}

void MoveHost::StartTarget(uint32_t conn, uint32_t move_id, const nlohmann::json &body, uint64_t now_ms)
{
	zm::Prepare p;
	std::string error;
	const auto refuse = [&](const std::string &why) {
		LogWarning("[host] Move [{}] (target): refused: {}", move_id, why);
		m_link.Send(conn, zm::ControlFrame(move_id, {{"op", zm::op::kPrepared}, {"ok", false}, {"reason", why}}));
	};
	if (!zm::ParsePrepare(body, p, error)) {
		refuse(error);
		return;
	}
	size_t shadows = 0;
	for (const auto &t : m_targets) {
		shadows += t->m->Ended() ? 0 : 1;
	}
	const size_t max_shadows = static_cast<size_t>(std::max(1, RuleI(ZoneState, ShadowsPerHost)));
	if (shadows >= max_shadows) {
		refuse(fmt::format("this host keeps [{}] shadow zone(s) already (ZoneState:ShadowsPerHost)", shadows));
		return;
	}
	ZoneSpec spec;
	spec.name     = p.zone;
	spec.instance = p.instance_id;
	if (m_driver.Find(spec)) {
		refuse("the zone runs on this host already");
		return;
	}
	if (m_driver.RefusesStarts()) {
		refuse("this host is shutting down");
		return;
	}
	auto t   = std::make_unique<Target>();
	t->host  = this;
	t->id    = move_id;
	t->local = m_next_id++;
	t->conn  = conn;
	t->spec  = spec;
	auto ch     = std::make_shared<zmz::Channel>();
	ch->move_id = move_id;
	ch->source  = false;
	ZoneStateLink *link = &m_link;
	ch->send    = [link, conn](std::string frame) { link->Send(conn, std::move(frame)); };
	auto q      = m_queue;
	ch->to_host = [q](std::function<void()> fn) { q->Post(std::move(fn)); };
	const uint32_t local = t->local;
	ch->owner_accepted = [this, local] {
		if (auto *tg = TargetById(local)) {
			tg->m->OnOwnerAccepted(NowMs());
		}
	};
	t->ch = ch;
	LogInfo("[host] Move [{}] (target): [{}] from host [{}] at epoch [{}], mode [{}]: starting the shadow", move_id,
		spec.Text(), p.source, p.epoch, zm::ModeName(p.mode));
	t->m = std::make_unique<zm::TargetMove>(move_id, p, *t);
	Target *raw = t.get();
	m_targets.push_back(std::move(t));
	raw->m->Start(now_ms);
}

void MoveHost::OnLink(const ZoneStateLink::Message &msg)
{
	const uint64_t now = NowMs();
	if (msg.kind != ZoneStateLink::Message::Kind::Frame) {
		const bool up = msg.kind == ZoneStateLink::Message::Kind::Up;
		if (!msg.inbound) {
			if (auto *s = FindSource(msg.conn)) {
				s->m->OnLink(up, now);
			}
			return;
		}
		if (!up) {
			for (auto &t : m_targets) {
				if (t->conn == msg.conn) {
					t->m->OnLink(false, now);
				}
			}
		}
		return;
	}
	zm::Frame   f;
	std::string error;
	if (!zm::DecodeFrame(msg.bytes, f, error)) {
		LogWarning("[host] State link: a frame was dropped: {}", error);
		return;
	}
	if (!msg.inbound) {
		auto *s = FindSource(msg.conn);
		if (!s || f.kind != zm::FrameKind::Control) {
			return;
		}
		const auto body = nlohmann::json::parse(f.payload, nullptr, false);
		if (body.is_discarded()) {
			return;
		}
		s->m->OnMessage(body.value("op", std::string()), body, now);
		return;
	}
	if (f.kind == zm::FrameKind::Control) {
		const auto body = nlohmann::json::parse(f.payload, nullptr, false);
		if (body.is_discarded()) {
			LogWarning("[host] State link: a control frame of move [{}] is not JSON", f.move_id);
			return;
		}
		const std::string op = body.value("op", std::string());
		if (op == zm::op::kPrepare) {
			StartTarget(msg.conn, f.move_id, body, now);
			return;
		}
		if (auto *t = FindTarget(msg.conn, f.move_id)) {
			t->m->OnMessage(op, body, now);
		}
		return;
	}
	if (f.kind == zm::FrameKind::Session) {
		// C5-5: a seamless player's input (client-resume.md 8.2), after the commit: the move may have ended here
		// already (its target reaped), so the zone it went to is looked up among the recent ones too
		ZoneSpec spec;
		bool     found = false;
		if (auto *t = FindTarget(msg.conn, f.move_id)) {
			spec  = t->spec;
			found = true;
		}
		else if (auto it = m_recent.find(f.move_id); it != m_recent.end() && it->second.conn == msg.conn) {
			spec  = it->second.spec;
			found = true;
		}
		if (!found) {
			LogWarning("[host] Move [{}]: a session chunk for no move here was dropped", f.move_id);
			return;
		}
		const uint32_t mid = f.move_id;
		auto payload = std::make_shared<std::string>(std::move(f.payload));
		if (!Exec(m_driver, spec, [mid, payload] { zmz::SessionChunkIn(mid, *payload); })) {
			LogWarning("[host] Move [{}]: a session chunk could not be handed to the zone thread of [{}]", mid,
				spec.Text());
		}
		return;
	}
	auto *t = FindTarget(msg.conn, f.move_id);
	if (!t) {
		return;
	}
	if (f.kind == zm::FrameKind::State) {
		t->m->OnState(std::move(f.payload), now);
		return;
	}
	uint16_t    opcode = 0;
	std::string message;
	if (!zm::DecodeForward(f.payload, opcode, message, error)) {
		LogWarning("[host] Move [{}]: a forward was dropped: {}", f.move_id, error);
		return;
	}
	t->m->OnForward(opcode, std::move(message), now);
}

void MoveHost::OnReport(const ZoneReport &r)
{
	const uint64_t now = NowMs();
	for (auto &t : m_targets) {
		if (!(t->spec == r.spec) || t->m->Ended()) {
			continue;
		}
		switch (r.report.kind) {
			case zt::ReportKind::Started:
				Exec(m_driver, t->spec, [c = t->ch] { zmz::Attach(c); });
				t->m->OnShadowStarted(true, "", now);
				break;
			case zt::ReportKind::BootFailed:
				t->m->OnShadowStarted(false, r.report.text.empty() ? "boot failed" : r.report.text, now);
				break;
			case zt::ReportKind::Stopped:
				t->started_zone = false;
				t->m->OnZoneGone(fmt::format("exit code {}", r.report.code), now);
				break;
			default: break;
		}
	}
	for (auto &s : m_sources) {
		if (!(s->spec == r.spec) || s->m->Ended()) {
			continue;
		}
		switch (r.report.kind) {
			case zt::ReportKind::Resumed:
				if (r.report.text == zt::ResumeReasonName(zt::ResumeReason::Timeout)) {
					s->m->OnResumedByDeadline(now);
				}
				break;
			case zt::ReportKind::Held:
				if (r.report.text == "deadline") {
					s->m->OnHeldByDeadline(r.report.epoch, now);
				}
				break;
			case zt::ReportKind::Stopped:
				s->m->OnZoneGone(fmt::format("exit code {}", r.report.code), now);
				break;
			default: break;
		}
	}
}

void MoveHost::Pump(uint64_t now_ms)
{
	for (auto &fn : m_queue->Take()) {
		fn();
	}
	for (auto &s : m_sources) {
		s->m->Tick(now_ms);
	}
	for (auto &t : m_targets) {
		t->m->Tick(now_ms);
		t->Flush();
	}
	Reap();
}

void MoveHost::Reap()
{
	const uint64_t now = NowMs();
	for (auto it = m_recent.begin(); it != m_recent.end();) {
		it = it->second.until_ms <= now ? m_recent.erase(it) : std::next(it);
	}
	for (auto it = m_sources.begin(); it != m_sources.end();) {
		Source &s = **it;
		if (!s.m->Ended()) {
			++it;
			continue;
		}
		LogInfo("[host] Move [{}] of [{}] ended ({}): HS_MOVE_TIMINGS side=source mode={} {}", s.id, s.spec.Text(),
			zm::SourceStageName(s.m->Stage()), zm::ModeName(s.m->Request().mode), s.m->Times().Line());
		m_link.Close(s.conn->load());
		it = m_sources.erase(it);
	}
	for (auto it = m_targets.begin(); it != m_targets.end();) {
		Target &t = **it;
		if (!t.m->Ended()) {
			++it;
			continue;
		}
		t.Flush();
		LogInfo("[host] Move [{}] of [{}] ended ({}): HS_MOVE_TIMINGS side=target mode={} {}", t.id, t.spec.Text(),
			zm::TargetStageName(t.m->Stage()), zm::ModeName(t.m->Prep().mode), t.m->Times().Line());
		if (t.m->Stage() == zm::TargetStage::Done) {
			Exec(m_driver, t.spec, [] { zmz::Detach(); });
			// C5-5: the source's session chunks may still come (up to its fence wait after the commit)
			m_recent[t.id] = Recent{t.spec, t.conn, NowMs() + kRecentKeepMs};
		}
		it = m_targets.erase(it);
	}
}

std::vector<std::string> MoveHost::Status() const
{
	std::vector<std::string> out;
	for (const auto &s : m_sources) {
		out.push_back(fmt::format("move {} source {} -> {} stage {}", s->id, s->spec.Text(), s->m->Request().target,
			zm::SourceStageName(s->m->Stage())));
	}
	for (const auto &t : m_targets) {
		out.push_back(fmt::format("move {} target {} <- {} stage {}", t->id, t->spec.Text(), t->m->Prep().source,
			zm::TargetStageName(t->m->Stage())));
	}
	return out;
}

} // namespace hs::zonehost
