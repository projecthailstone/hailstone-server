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
#include "world/world_cluster.h"

#include "common/eqemu_logsys.h"
#include "common/event/timer.h"
#include "common/events/player_event_logs.h"
#include "world/world_control_link.h"
#include "common/hailstone/resume_metrics.h"
#include "common/hs_build_id.h"
#include "common/hs_live_ops.h"
#include "common/hs_world_handover.h"
#include "common/rulesys.h"
#include "common/servertalk.h"
#include "common/server_reload_types.h"
#include "common/timer.h"
#include "world/dynamic_zone.h"
#include "world/dynamic_zone_manager.h"
#include "world/world_leader.h"
#include "world/world_warm.h"
#include "world/worlddb.h"
#include "world/zonelist.h"
#include "world/zoneserver.h"

#include "fmt/ranges.h"


#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <cstring>
#include <memory>
#include <set>
#include <vector>

namespace WorldCluster {

namespace {

namespace cl    = hs::cluster;
namespace proto = hs::control::protocol;
using nlohmann::json;

cl::ResyncWait                       g_wait;
cl::ClockVote                        g_clock_vote;
std::map<uint32, cl::ZoneResync>     g_resyncs;
std::set<uint32>                     g_held_time; // zone servers whose ServerOP_GetWorldTime waits for the wait's end
bool                                 g_clock_adopted = false;
bool                                 g_handing_over  = false; // world stopped: main loop and messages
bool                                 g_handover_began = false; // world.handover sent to the hosts
nlohmann::json                       g_handover_body;          // what they got, for a zone that connects meanwhile
std::vector<std::unique_ptr<EQ::Timer>> g_handover_timers;
hs::resume::ReportStore              g_resume_reports; // C5-8: the last resume.metrics per zone server, as received
cl::ReloadBook                       g_reload_book;    // HS Control Rules reload receipts, memory-only

uint64_t NowMs()
{
	return Timer::GetCurrentTime();
}

uint64_t ReloadNowMs()
{
	return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count());
}

void Send(ZoneServer* zs, const json& body, uint32 request_id = 0)
{
	if (!zs) {
		return;
	}
	std::string bytes, error;
	cl::Envelope envelope;
	envelope.request_id = request_id;
	envelope.json       = proto::Dump(body); // as EncodeBody: invalid UTF-8 replaced, never thrown
	if (!cl::Encode(envelope, bytes, &error)) {
		LogError("HsCluster: [{}] to zone server [{}] not sent: {}", body.value("op", std::string("?")), zs->GetID(), error);
		return;
	}
	ServerPacket pack(ServerOP_HsCluster, static_cast<uint32>(bytes.size()));
	memcpy(pack.pBuffer, bytes.data(), bytes.size());
	zs->SendPacket(&pack);
}

std::vector<uint32> Expected()
{
	std::vector<uint32> ids;
	for (const auto& z : ZSList::Instance()->getZoneServerList()) {
		if (z->GetZoneID() != 0) {
			ids.push_back(z->GetID());
		}
	}
	return ids;
}

void SendWorldTime(ZoneServer* zs)
{
	ServerPacket pack(ServerOP_SyncWorldTime, sizeof(eqTimeOfDay));
	auto tod            = (eqTimeOfDay*) pack.pBuffer;
	tod->start_eqtime   = ZSList::Instance()->worldclock.getStartEQTime();
	tod->start_realtime = ZSList::Instance()->worldclock.getStartRealTime();
	zs->SendPacket(&pack);
}

void SaveWorldTime()
{
	TimeOfDay_Struct tod{};
	ZSList::Instance()->worldclock.GetCurrentEQTimeOfDay(time(nullptr), &tod);
	if (!database.SaveTime(tod.minute, tod.hour, tod.day, tod.month, tod.year)) {
		LogEqTime("Failed to save eqtime");
	}
}

void MarkGuildOnline(const std::vector<cl::ZoneResync>& resyncs)
{
	const auto ids = cl::GuildOnlineIds(resyncs);
	if (ids.empty()) {
		return;
	}
	auto r = database.QueryDatabase(cl::GuildOnlineSql(ids));
	if (!r.Success()) {
		LogError("HsCluster: guild online re-mark for [{}] characters failed", ids.size());
		return;
	}
	LogInfo("HsCluster: [{}] reported guild members, [{}] marked online again", ids.size(), r.RowsAffected());
}

void RecomputeDynamicZones()
{
	for (auto& [id, dz] : dynamic_zone_manager.dynamic_zone_cache) {
		if (dz) {
			dz->CacheMemberStatuses();
		}
	}
}

void SendDone(ZoneServer* zs)
{
	cl::ResyncDone d;
	d.world_epoch    = WorldLeader::WorldEpoch();
	d.zone_server_id = zs->GetID();
	d.clock_adopted  = g_clock_adopted;
	Send(zs, cl::ResyncDoneJson(d));
}

void FinishWait(const std::vector<uint32>& expected)
{
	g_wait.Finish();
	const auto missing = g_wait.Missing(expected);

	// the clock (4.4 step 5): the one most zones reported, all of them from the old world
	auto& clock = ZSList::Instance()->worldclock;
	if (auto w = g_clock_vote.Winner()) {
		TimeOfDay_Struct start{};
		start.hour   = w->hour;
		start.minute = w->minute;
		start.day    = w->day;
		start.month  = w->month;
		start.year   = w->year;
		const auto own = clock.getStartEQTime();
		if (own.hour != start.hour || own.minute != start.minute || own.day != start.day || own.month != start.month ||
			own.year != start.year || clock.getStartRealTime() != static_cast<time_t>(w->realtime)) {
			clock.SetCurrentEQTimeOfDay(start, static_cast<time_t>(w->realtime));
			g_clock_adopted = true;
			SaveWorldTime();
		}
		LogInfo(
			"HsCluster: world clock [{}], the one most of [{}] zone clocks gave (start [{}-{}-{} {}:{:02}] at [{}])",
			g_clock_adopted ? "adopted" : "kept, it matches", g_clock_vote.Votes(), w->year,
			w->month, w->day, w->hour, w->minute, w->realtime
		);
	}

	std::vector<cl::ZoneResync> all;
	for (const auto& [id, r] : g_resyncs) {
		all.push_back(r);
	}
	MarkGuildOnline(all);
	RecomputeDynamicZones();

	size_t done = 0;
	for (auto id : g_wait.ResyncedSet()) {
		if (auto zs = ZSList::Instance()->FindByID(id)) {
			SendDone(zs);
			++done;
		}
	}
	if (g_clock_adopted || g_clock_vote.Distinct() > 1) {
		// every zone runs world's clock again, also those that reported a clock that was not adopted (a zone with a
		// localized time ignores it, as it ignores every time sync); the held requests are answered with it
		ZSList::Instance()->SendTimeSync();
	}
	else {
		for (auto id : g_held_time) {
			if (auto zs = ZSList::Instance()->FindByID(id)) {
				SendWorldTime(zs);
			}
		}
	}
	LogInfo(
		"HsCluster: resync wait over: [{}] zones resynced, [{}] running zones did not{}; [{}] held time requests answered",
		done, missing.size(), missing.empty() ? "" : fmt::format(" (zone servers {})", fmt::join(missing, ", ")),
		g_held_time.size()
	);
	g_held_time.clear();
}

// --- the handover's steps on world ---

class WorldSteps : public cl::HandoverSteps {
public:
	Reply                 reply;
	cl::HandoverDecision  decision;

	void Refuse(const std::string& reason) override
	{
		LogWarning("HsCluster: world.handover refused: {}", reason);
		reply(proto::Status::Refused, json{{"op", cl::op::kWorldHandover}, {"result", "refused"}, {"message", reason}});
	}
	void StopProcessing() override
	{
		g_handing_over = true;
		LogInfo("HsCluster: world.handover: the main loop and incoming messages stop");
	}
	void SaveState() override
	{
		SaveWorldTime();
		// D5-5 (hot-patch-ops.md 8.2 R-W3): the next leader takes over a running cluster and keeps the content version
		if (!database.QueryDatabase(hs::world_handover::MarkSql()).Success()) {
			LogWarning("HsCluster: world.handover: the handover mark was not written; the next leader withdraws the content version");
		}
		if (!RuleB(Logging, PlayerEventsQSProcess)) {
			// written now: Process() writes only when its batch timer is due, and this process exits in 100 ms
			PlayerEventLogs::Instance()->Flush();
		}
	}
	size_t SendToHosts(const json& body) override
	{
		LogInfo(
			"HsCluster: world.handover: [{}] hands over (world_epoch [{}]){}", WorldLeader::HolderId(),
			WorldLeader::WorldEpoch(),
			decision.standby.empty() ? std::string(" with no standby ready (forced)") : " to standby [" + decision.standby + "]"
		);
		g_handover_body = body;
		size_t n = 0;
		for (const auto& z : ZSList::Instance()->getZoneServerList()) {
			Send(z.get(), body);
			++n;
		}
		return n;
	}
	void After(uint64_t ms, std::function<void()> fn) override
	{
		g_handover_timers.push_back(std::make_unique<EQ::Timer>(ms, false, [fn](EQ::Timer*) { fn(); }));
	}
	void ReleaseLock() override
	{
		WorldLeader::Stop();
		LogInfo("HsCluster: world.handover: the leader lock is released");
	}
	void ReplyDone(size_t hosts) override
	{
		reply(proto::Status::Ok, json{
			{"op", cl::op::kWorldHandover}, {"result", "done"}, {"hosts", hosts},
			{"world_epoch", WorldLeader::WorldEpoch()}, {"holder_id", WorldLeader::HolderId()},
			{"standby", decision.standby},
		});
	}
	void Exit(int code) override
	{
		LogInfo("HsCluster: world.handover: exiting [{}]", code);
		EQEmuLogSys::Instance()->CloseFileLogs();
		std::_Exit(code);
	}
};

WorldSteps g_steps; // lives as long as the process: RunHandover's timers call back into it

} // namespace

json HelloBody(uint32 zone_server_id)
{
	cl::WorldHello h;
	h.world_epoch    = WorldLeader::WorldEpoch();
	h.holder_id      = WorldLeader::HolderId();
	h.build          = hs::BuildId();
	h.warm           = WorldWarm::Warm(); // W5-4b: this boot kept the cluster's state
	h.zone_server_id = zone_server_id;
	h.resume_metrics = true;              // C5-8: this world keeps the zones' resume.metrics reports
	h.logs_reload_receipts = true;        // D5-8: this world accepts Logs reload receipts from new zone peers
	return cl::HelloJson(h);
}

void SendHello(ZoneServer* zs)
{
	Send(zs, HelloBody(zs->GetID()));
	if (g_handover_began && !g_handover_body.is_null()) {
		// a zone that connects while the handover runs holds as well (it accepts this hello first, then holds)
		Send(zs, g_handover_body);
	}
}

void SendBody(ZoneServer* zs, const json& body, uint32 request_id)
{
	Send(zs, body, request_id);
}

// zone.owner (S5-14, common/hs_zone_routing.h): the claim is kept on the zone server; it registers now when the
// server runs that zone already, else at its SetZone. A request_id gets the outcome back.
void ZoneOwner(ZoneServer* zs, uint32 request_id, const json& body)
{
	namespace zr = hs::zone_routing;
	zr::ZoneOwner z;
	std::string   error;
	if (!zr::ParseZoneOwner(body, z, error)) {
		LogWarning("HsCluster: zone.owner from zone server [{}] dropped: {}", zs->GetID(), error);
		return;
	}
	ZoneServer::OwnerClaim claim;
	claim.zone_id     = z.zone_id;
	claim.instance_id = z.instance_id;
	claim.epoch       = z.epoch;
	claim.role        = z.role;
	zs->SetOwnerClaim(claim);
	LogInfo(
		"HsCluster: zone.owner from zone server [{}]: zone [{}] instance [{}] epoch [{}] as [{}]", zs->GetID(),
		z.zone_id, z.instance_id, z.epoch, zr::RoleName(z.role)
	);

	zr::OwnerReply reply;
	if (zs->GetZoneID() == z.zone_id && zs->GetInstanceID() == z.instance_id && !zs->IsBootingUp()) {
		const auto out = ZSList::Instance()->RegisterZone(zs);
		reply.accepted = out.state == zr::State::Owner;
		reply.state    = out.state;
		reply.owner    = out.owner;
		reply.epoch    = out.highest;
		reply.reason   = out.reason;
	} else {
		reply.accepted = false;
		reply.state    = zr::State::Standby;
		reply.owner    = ZSList::Instance()->Routing().Owner({z.zone_id, z.instance_id});
		reply.epoch    = ZSList::Instance()->Routing().HighestEpoch({z.zone_id, z.instance_id});
		reply.reason   = "kept until this zone server runs that zone (its SetZone)";
	}
	if (request_id) {
		Send(zs, zr::OwnerReplyJson(reply), request_id);
	}
}

void OnMessage(ZoneServer* zs, const ServerPacket* pack)
{
	if (g_handing_over) {
		return;
	}
	cl::Envelope envelope;
	json         body;
	std::string  op, error;
	if (!cl::Decode(pack->pBuffer, pack->size, envelope, body, op, error)) {
		LogWarning("HsCluster: a message from zone server [{}] was dropped: {}", zs->GetID(), error);
		return;
	}
	if (op == cl::op::kReloadResult) {
		cl::ReloadResult result;
		if (!cl::ParseReloadResult(body, WorldLeader::WorldEpoch(), zs->GetID(), result, error) ||
		    result.type >= ServerReload::Type::Max) {
			LogWarning("HsCluster: reload.result from zone server [{}] dropped: {}", zs->GetID(),
				error.empty() ? "unsupported reload type" : error);
			return;
		}
		bool accepted = false;
		for (const auto generation : result.generations) {
			accepted = g_reload_book.Report(result.world_epoch, zs->GetID(), result.type, generation, result.succeeded) || accepted;
		}
		if (accepted) {
			const bool logs_reload = result.type == static_cast<uint32_t>(ServerReload::Type::Logs);
			const char *outcome = result.succeeded ? (logs_reload ? "handler-completed" : "success") : "failure";
			LogInfo("HsCluster: reload.result from zone server [{}] epoch [{}] type [{}] generations [{}] outcome [{}]",
				zs->GetID(), result.world_epoch, ServerReload::GetName(static_cast<ServerReload::Type>(result.type)),
				fmt::join(result.generations, ","), outcome);
		} else {
			LogDebug("HsCluster: reload.result from zone server [{}] did not match a pending HS Control reload", zs->GetID());
		}
		return;
	}
	if (op == "player.result") {
		if (body.is_object() && body.contains("world_epoch") && body["world_epoch"].is_number_unsigned() &&
		    body["world_epoch"].get<uint64>() != 0 && body.contains("serial") && body["serial"].is_number_unsigned() &&
		    body["serial"].get<uint64>() > 0 && body["serial"].get<uint64>() <= UINT32_MAX &&
		    body.contains("ok") && body["ok"].is_boolean()) {
			const auto message = body.contains("message") && body["message"].is_string()
				? body["message"].get<std::string>() : std::string{};
			const bool outcome_unknown = body.contains("outcome_unknown") && body["outcome_unknown"].is_boolean() &&
				body["outcome_unknown"].get<bool>();
			WorldControlLink::PlayerResult(zs->GetID(), body["world_epoch"].get<uint64>(),
				static_cast<uint32>(body["serial"].get<uint64>()), body["ok"].get<bool>(), outcome_unknown, message);
		}
		return;
	}
	if (op == "player.inspect.result") {
		if (body.is_object() && body.contains("world_epoch") && body["world_epoch"].is_number_unsigned() &&
		    body["world_epoch"].get<uint64>() != 0 && body.contains("serial") && body["serial"].is_number_unsigned() &&
		    body["serial"].get<uint64>() > 0 && body["serial"].get<uint64>() <= UINT32_MAX &&
		    body.contains("result") && body["result"].is_object() &&
		    body["result"].dump().size() <= hs::live::kPlayerInspectMaxBytes) {
			WorldControlLink::PlayerInspectResult(zs->GetID(), body["world_epoch"].get<uint64>(),
				static_cast<uint32>(body["serial"].get<uint64>()), body["result"]);
		}
		return;
	}
	if (op == hs::zone_routing::op::kZoneOwner) {
		ZoneOwner(zs, envelope.request_id, body);
		return;
	}
	if (op == hs::resume::kMetricsOp) {
		// C5-8: kept as sent (hs-control reads the counters); a report that does not parse is dropped; an unloaded
		// zone's last report drops what world kept for it
		hs::resume::ZoneReport r;
		const bool unloaded = hs::resume::IsUnloadedReport(body);
		if (!g_resume_reports.Accept(zs->GetID(), std::move(body), static_cast<int64>(std::time(nullptr)), error, &r)) {
			LogWarning("HsCluster: resume.metrics from zone server [{}] dropped: {}", zs->GetID(), error);
			return;
		}
		if (unloaded) {
			LogDebug("HsCluster: resume.metrics from zone server [{}]: its zone unloaded, report dropped", zs->GetID());
			return;
		}
		LogDebug(
			"HsCluster: resume.metrics from zone server [{}] zone [{}]: offers [{}] hellos [{}] accepted [{}] refused [{}] "
			"resyncs [{}]", zs->GetID(), r.zone, r.counters.Offers(), r.counters.hellos, r.counters.Accepted(),
			r.counters.Refused(), r.counters.Resyncs()
		);
		return;
	}
	if (op != cl::op::kZoneResync) {
		LogWarning("HsCluster: zone server [{}] sent [{}], which world does not take", zs->GetID(), op);
		return;
	}
	cl::ZoneResync r;
	if (!cl::ParseResync(body, r, error)) {
		LogWarning("HsCluster: zone.resync from zone server [{}] dropped: {}", zs->GetID(), error);
		return;
	}
	LogInfo(
		"HsCluster: zone.resync from zone server [{}] (was [{}]) zone [{}] instance [{}] holder [{}] epoch [{}]: "
		"[{}] players [{}] groups [{}] raids, group ids [{}-{}]{}",
		zs->GetID(), r.zone_server_id, r.zone_id, r.instance_id, r.holder_id, r.holder_epoch, r.players.size(),
		r.groups.size(), r.raids.size(), r.group_id_next, r.group_id_last, r.eq_clock ? "" : ", no clock"
	);

	g_resyncs[zs->GetID()] = r;
	g_wait.Resynced(zs->GetID());

	if (!g_wait.Over()) {
		// one vote per zone: a zone that reconnects during the wait under a new zone server id is not counted twice
		if (r.eq_clock && !g_clock_vote.Add(cl::ClockVote::VoteKey(r.zone_id, r.instance_id), *r.eq_clock)) {
			LogInfo("HsCluster: zone [{}] instance [{}] has voted on the clock already", r.zone_id, r.instance_id);
		}
		return;
	}
	// after the wait: this zone alone (a zone that booted after its hello has no players to re-mark)
	if (!r.players.empty()) {
		MarkGuildOnline({r});
		RecomputeDynamicZones();
	}
	SendDone(zs);
}

bool HoldWorldTime(ZoneServer* zs)
{
	if (g_wait.Over()) {
		return false;
	}
	g_held_time.insert(zs->GetID());
	LogInfo("HsCluster: zone server [{}] asked for the world time during the resync wait; held", zs->GetID());
	return true;
}

void ZoneGone(uint32 zone_server_id)
{
	g_reload_book.Gone(zone_server_id);
	g_wait.Gone(zone_server_id);
	g_resyncs.erase(zone_server_id);
	g_held_time.erase(zone_server_id);
	g_resume_reports.Gone(zone_server_id);
}

nlohmann::json ResumeMetricsJson()
{
	return g_resume_reports.Json(static_cast<int64>(std::time(nullptr)));
}

bool TrackReloadDispatch(uint64_t generation, uint32_t type, bool world_succeeded,
	                     const std::vector<uint32_t>& reporting_peers, const std::vector<uint32_t>& untracked_peers)
{
	const bool tracked = g_reload_book.Begin(WorldLeader::WorldEpoch(), generation, type, world_succeeded,
	                                         reporting_peers, untracked_peers, ReloadNowMs());
	if (!tracked) {
		LogWarning("HsCluster: reload generation [{}] could not be tracked", generation);
	}
	return tracked;
}

nlohmann::json ReloadStatusJson(uint64_t generation)
{
	return g_reload_book.StatusJson(generation, ReloadNowMs());
}

void Process()
{
	if (g_handing_over) {
		return;
	}
	const auto now = NowMs();
	if (!g_wait.Started()) {
		g_wait.Start(now);
		LogInfo("HsCluster: resync wait started (world_epoch [{}])", WorldLeader::WorldEpoch());
	}
	else if (!g_wait.Over()) {
		const auto expected = Expected();
		if (g_wait.Due(now, expected)) {
			FinishWait(expected);
		}
	}
	// W5-4b: the grace period, the precise clears at the end of the wait, housekeeping
	WorldWarm::Process(g_wait.Over(), g_resyncs);
}

bool HandingOver()
{
	return g_handing_over;
}

bool HandoverBegan()
{
	return g_handover_began;
}

void Handover(const json& body, Reply reply)
{
	cl::HandoverRequest request;
	std::string         error;
	if (!cl::ParseHandoverRequest(body, request, error)) {
		reply(proto::Status::Refused, json{{"op", cl::op::kWorldHandover}, {"result", "refused"}, {"message", error}});
		return;
	}
	std::optional<std::vector<cl::StandbyRow>> standbys;
	auto r = database.QueryDatabase(cl::StandbySql(WorldLeader::HolderId()));
	if (r.Success()) {
		standbys.emplace();
		for (auto row : r) {
			cl::StandbyRow s;
			s.holder_id = row[0] ? row[0] : "";
			s.age_ms    = row[1] ? std::strtoll(row[1], nullptr, 10) : -1;
			standbys->push_back(s);
		}
	}
	LogInfo(
		"HsCluster: world.handover asked by [{}] ({}){}", request.admin.empty() ? "hs-control" : request.admin,
		request.source.empty() ? "?" : request.source, request.force ? ", forced" : ""
	);
	auto decision = cl::DecideHandover(WorldLeader::Leading(), g_handover_began, standbys, request);
	if (!decision.ok) {
		// answered here, not through g_steps: a running handover's reply must stay its own
		LogWarning("HsCluster: world.handover refused: {}", decision.reason);
		reply(proto::Status::Refused, json{{"op", cl::op::kWorldHandover}, {"result", "refused"}, {"message", decision.reason}});
		return;
	}
	g_steps.reply    = std::move(reply);
	g_steps.decision = decision;
	g_handover_began = true;
	cl::RunHandover(
		g_steps, g_steps.decision,
		cl::HandoverJson(WorldLeader::WorldEpoch(), WorldLeader::HolderId(), cl::kHandoverHoldMs)
	);
}

const std::map<uint32, cl::ZoneResync>& Resyncs()
{
	return g_resyncs;
}

bool ZoneTakes(uint32 zone_server_id, const std::string& op)
{
	const auto it = g_resyncs.find(zone_server_id);
	return it != g_resyncs.end() && it->second.world_epoch == WorldLeader::WorldEpoch() &&
		std::find(it->second.takes.begin(), it->second.takes.end(), op) != it->second.takes.end();
}

} // namespace WorldCluster
