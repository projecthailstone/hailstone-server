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
#include "world/zone_host_link.h"

#include "common/eqemu_logsys.h"
#include "common/hs_cluster.h"
#include "common/hs_control_protocol.h"
#include "common/hs_placement.h"
#include "common/net/packet.h"
#include "common/net/servertalk_server_connection.h"
#include "common/servertalk.h"
#include "common/timer.h"
#include "common/util/uuid.h"
#include "common/zone_store.h"
#include "world/clientlist.h"
#include "world/world_cluster.h"
#include "world/world_config.h"
#include "world/zonelist.h"
#include "world/zoneserver.h"

#include "fmt/format.h"
#include "fmt/ranges.h"

#include <map>

// World's zone hosts (docs/server/zone-hosts.md 6.1, 6.2; slice H5-5c). See zone_host_link.h.

namespace WorldZoneHosts {

namespace {

namespace hh = hs::hosts;
namespace cl = hs::cluster;
using nlohmann::json;

struct Link {
	std::shared_ptr<EQ::Net::ServertalkServerConnection> connection;
	std::string                                          host; // after its hello
};

// a request world sent that is not a boot (a console's zone.stop or host.*): who to tell its answer
struct Request {
	uint64      conn = 0;
	std::string op;
	std::string host;
	std::string admin;
};

hh::HostList                  g_hosts;
std::map<uint64, Link>        g_links; // by world's id for the connection
std::map<uint32, Request>     g_requests; // by request id
hs::placement::Push           g_placement; // hs-control's last push (H5-7)
uint64                        g_next_conn    = 1;
uint32                        g_next_request = 0x40000000; // apart from the boots' (HostList counts those from 1)

uint64 NowMs()
{
	return Timer::GetCurrentTime();
}

void Tell(const std::string& admin, const std::string& text)
{
	if (!admin.empty()) {
		ZSList::Instance()->SendEmoteMessageRaw(admin.c_str(), 0, AccountStatus::Player, Chat::White, text.c_str());
	}
}

void Send(uint64 conn, const json& body, uint32 request_id = 0)
{
	auto it = g_links.find(conn);
	if (it == g_links.end() || !it->second.connection) {
		return;
	}
	cl::Envelope envelope;
	envelope.request_id = request_id;
	envelope.json       = hs::control::protocol::Dump(body);
	std::string bytes, error;
	if (!cl::Encode(envelope, bytes, &error)) {
		LogError("Zone hosts: [{}] to host [{}] not sent: {}", body.value("op", std::string("?")), it->second.host, error);
		return;
	}
	EQ::Net::DynamicPacket p;
	p.PutData(0, bytes.data(), bytes.size());
	it->second.connection->Send(ServerOP_HsCluster, p);
}

std::string ZoneText(const std::string& zone, uint32 instance_id)
{
	return instance_id ? fmt::format("{}@{}", zone, instance_id) : zone;
}

// a boot that will not happen: the players waiting on it are told at once, and the GM who asked
void Fail(const hh::Boot& b, const std::string& why)
{
	LogWarning(
		"Zone hosts: boot [{:#x}] of [{}] on host [{}] failed: {}", b.id, ZoneText(b.zone, b.instance_id), b.host, why
	);
	ClientList::Instance()->BootFailed(b.id);
	Tell(b.admin, fmt::format("Zone [{}] did not boot on host [{}]: {}", ZoneText(b.zone, b.instance_id), b.host, why));
}

// world's player counts for the hosts' zones (the host does not count players): from the zone servers whose launcher
// is host:<name>
void RefreshPlayers()
{
	for (const auto& z : ZSList::Instance()->getZoneServerList()) {
		const std::string launcher = z->GetLaunchName();
		if (launcher.rfind("host:", 0) != 0 || z->GetZoneID() == 0) {
			continue;
		}
		g_hosts.SetPlayers(launcher.substr(5), z->GetZoneID(), z->GetInstanceID(), z->NumPlayers());
	}
}

void FillZoneId(uint32& zone_id, const std::string& zone)
{
	if (zone_id == 0 && !zone.empty()) {
		zone_id = ZoneID(zone);
	}
}

void OnHello(uint64 conn, const json& body)
{
	hh::HostHello h;
	std::string   error;
	if (!hh::ParseHello(body, h, error)) {
		LogWarning("Zone hosts: a hello on connection [{}] dropped: {}", conn, error);
		return;
	}
	for (auto& z : h.zones) {
		FillZoneId(z.zone_id, z.zone);
	}
	uint64 replaced = 0;
	g_hosts.Hello(conn, h, NowMs(), &replaced);
	g_links[conn].host = h.host;
	if (replaced) {
		LogInfo("Zone hosts: host [{}] connected again: its older connection [{}] is dropped", h.host, replaced);
		auto it = g_links.find(replaced);
		if (it != g_links.end() && it->second.connection) {
			if (auto handle = it->second.connection->Handle()) {
				handle->Disconnect();
			}
		}
	}
	LogInfo(
		"Zone hosts: host [{}] (machine [{}], build [{}], release [{}], pid [{}]) at [{}]: ports [{}-{}], resume port "
		"[{}], max_zones [{}], [{}] zones, {}", h.host, h.machine, h.build, h.release.empty() ? "-" : h.release, h.pid,
		h.address, h.port_low, h.port_high, h.resume_port, h.max_zones, h.zones.size(),
		h.accepting ? "accepting" : "not accepting"
	);
}

void OnMetrics(uint64 conn, const json& body)
{
	hh::HostMetrics m;
	std::string     error;
	if (!hh::ParseMetrics(body, m, error)) {
		LogWarning("Zone hosts: metrics on connection [{}] dropped: {}", conn, error);
		return;
	}
	for (auto& z : m.zones) {
		FillZoneId(z.zone_id, z.zone);
	}
	g_hosts.Metrics(conn, m, NowMs());
	LogDebug(
		"Zone hosts: host [{}] metrics: [{}] zones, rss [{}] kB, private [{}] kB, [{}] threads", m.host, m.zones.size(),
		m.rss_kb, m.private_kb, m.threads
	);
}

void OnEvent(uint64 conn, const json& body)
{
	hh::ZoneEvent e;
	std::string   error;
	if (!hh::ParseZoneEvent(body, e, error)) {
		LogWarning("Zone hosts: an event on connection [{}] dropped: {}", conn, error);
		return;
	}
	FillZoneId(e.zone_id, e.zone);
	const auto* h    = g_hosts.FindConn(conn);
	const auto  host = h ? h->hello.host : std::string("?");
	g_hosts.Event(conn, e, NowMs());
	const auto zone = ZoneText(e.zone, e.instance_id);
	if (e.op == hh::op::kZoneStarted) {
		LogInfo("Zone hosts: [{}] started on host [{}] port [{}]", zone, host, e.port);
	}
	else if (e.op == hh::op::kZoneStopped) {
		LogInfo("Zone hosts: [{}] ended on host [{}] (stop [{}], exit code [{}])", zone, host, e.kind, e.code);
		// a boot the host refused as `exists` because this zone was ending: start it again now its slot is free; a
		// boot the host took whose zone ended before it registered failed
		bool retry = false;
		if (auto b = g_hosts.ZoneEnded(conn, e.zone_id, e.instance_id, e.zone, NowMs(), retry)) {
			if (retry) {
				Send(conn, hh::ZoneStartJson(hh::StartOf(*b)), b->request_id);
				LogInfo(
					"Zone hosts: boot [{:#x}] of [{}] on host [{}]: the zone it found there ended: zone.start sent again "
					"(retry {} of {})", b->id, zone, host, b->retries, hh::kBootRetries
				);
			}
			else {
				Fail(*b, "the zone ended on the host before it registered with world");
			}
		}
	}
	else if (e.op == hh::op::kZoneBootFailed) {
		if (auto b = g_hosts.BootFailed(conn, e.zone_id, e.instance_id, e.zone)) {
			Fail(*b, "boot_failed: " + e.reason);
		}
		else {
			LogWarning("Zone hosts: [{}] did not boot on host [{}]: {}", zone, host, e.reason);
		}
	}
	else if (e.op == hh::op::kZoneStuck || e.op == hh::op::kZoneDbStall) {
		LogWarning("Zone hosts: host [{}] reports [{}]: {}", host, e.op, e.reason);
	}
	else {
		LogInfo("Zone hosts: host [{}] reports [{}] for [{}] ({}{})", host, e.op, zone, e.kind,
		        e.epoch ? fmt::format(", epoch {}", e.epoch) : "");
	}
}

void OnReply(uint64 conn, uint32 request_id, const json& body)
{
	hh::Reply   r;
	std::string error;
	if (!hh::ParseReply(body, r, error)) {
		LogWarning("Zone hosts: a reply on connection [{}] dropped: {}", conn, error);
		return;
	}
	const auto* h    = g_hosts.FindConn(conn);
	const auto  host = h ? h->hello.host : std::string("?");
	if (r.op == hh::op::kZoneStart) {
		if (auto failed = g_hosts.Answer(conn, request_id, r)) {
			Fail(*failed, fmt::format("{} {}: {}", hh::StatusName(r.status), r.reason, r.message));
			return;
		}
		LogInfo(
			"Zone hosts: host [{}] {} zone.start of [{}]{}", host,
			r.status == hh::Status::Ok ? "took" : "already has (it registers, or its zone.stopped starts it again)",
			ZoneText(r.zone, r.instance_id),
			r.port ? fmt::format(" on port [{}]", r.port) : ""
		);
		return;
	}
	auto it = g_requests.find(request_id);
	if (it == g_requests.end() || it->second.conn != conn) {
		LogInfo("Zone hosts: host [{}] answered [{}] {}: {}", host, r.op, hh::StatusName(r.status), r.message);
		return;
	}
	const auto req = it->second;
	g_requests.erase(it);
	const auto text = fmt::format(
		"Host [{}] {} [{}]{}{}", host, r.status == hh::Status::Ok ? "did" : hh::StatusName(r.status), r.op,
		r.zone.empty() ? "" : " for " + ZoneText(r.zone, r.instance_id),
		r.status == hh::Status::Ok ? "" : fmt::format(" ({}: {})", r.reason, r.message)
	);
	LogInfo("Zone hosts: {}", text);
	Tell(req.admin, text);
}

void OnMessage(uint64 conn, const EQ::Net::Packet& p)
{
	if (WorldCluster::HandingOver()) {
		return; // W5-3: this world is leaving; the next leader hears from the host
	}
	cl::Envelope envelope;
	json         body;
	std::string  op, error;
	if (!cl::Decode(p.Data(), p.Length(), envelope, body, op, error)) {
		LogWarning("Zone hosts: a message on connection [{}] dropped: {}", conn, error);
		return;
	}
	if (op == hh::op::kHello) {
		OnHello(conn, body);
	}
	else if (op == hh::op::kMetrics) {
		OnMetrics(conn, body);
	}
	else if (envelope.request_id != 0 && body.contains("result")) {
		OnReply(conn, envelope.request_id, body);
	}
	else if (hh::IsZoneEvent(op)) {
		OnEvent(conn, body);
	}
	else {
		LogWarning("Zone hosts: [{}] on connection [{}] is not an op of the host link: dropped", op, conn);
	}
}

uint64 ConnOf(const std::string& host)
{
	const auto* h = g_hosts.Find(host);
	return h ? h->conn : 0;
}

} // namespace

void Add(std::shared_ptr<EQ::Net::ServertalkServerConnection> connection)
{
	const uint64 conn = g_next_conn++;
	g_links[conn]     = Link{connection, ""};
	std::weak_ptr<EQ::Net::ServertalkServerConnection> weak = connection;
	connection->OnMessage(ServerOP_HsCluster, [conn, weak](uint16, EQ::Net::Packet& p) {
		auto c = weak.lock();
		auto it = g_links.find(conn);
		if (c && it != g_links.end() && it->second.connection == c) {
			OnMessage(conn, p);
		}
	});
	// world.hello first, as on every zone connection (W5-3); zone_server_id 0: a host is no zone server
	Send(conn, WorldCluster::HelloBody(0));
	LogInfo("Zone hosts: new host link [{}] from [{}]", conn, connection->GetUUID());
}

void Remove(std::shared_ptr<EQ::Net::ServertalkServerConnection> connection)
{
	for (auto it = g_links.begin(); it != g_links.end(); ++it) {
		if (it->second.connection && it->second.connection->GetUUID() == connection->GetUUID()) {
			const uint64 conn = it->first;
			const auto   host = it->second.host;
			g_links.erase(it);
			for (auto r = g_requests.begin(); r != g_requests.end();) {
				r = r->second.conn == conn ? g_requests.erase(r) : std::next(r);
			}
			for (const auto& b : g_hosts.Gone(conn)) {
				Fail(b, "the host's link went before the zone came up");
			}
			LogInfo("Zone hosts: host [{}] link [{}] gone", host.empty() ? "?" : host, conn);
			return;
		}
	}
}

bool CrashLimitDown(uint32 zone_id, uint32 instance_id)
{
	const auto hint = hs::placement::HintFor(g_placement, zone_id, instance_id);
	return hint.only && hint.preferred == "crash-limit-down";
}

uint32 BootInProgress(uint32 zone_id, uint32 instance_id)
{
	const auto* b = g_hosts.Booting(zone_id, instance_id, NowMs());
	return b ? b->id : 0;
}

uint32 Boot(uint32 zone_id, uint32 instance_id, hh::StartReason reason, bool is_static, const std::string& admin)
{
	if (zone_id == 0 || WorldCluster::HandingOver()) {
		return 0;
	}
	if (const auto id = BootInProgress(zone_id, instance_id)) {
		return id; // 6.2 step 1: two players zoning in at once start it once
	}
	RefreshPlayers();
	// 6.2 step 2 (H5-7): hs-control's placement names a pinned, static or isolated zone's primary; an isolated zone
	// boots only there, and no other zone goes to an isolation host
	const auto  hint = hs::placement::HintFor(g_placement, zone_id, instance_id);
	const auto* host = g_hosts.Choose(hint.preferred, "", hint.only);
	if (!host) {
		if (hint.only) {
			LogWarning(
				"Zone hosts: [{}] is isolated on host [{}] (hs-control's placement), which cannot take it now: not booted",
				ZoneName(zone_id, true), hint.preferred
			);
		}
		return 0;
	}
	hh::ZoneStart s;
	s.zone        = ZoneName(zone_id, true);
	s.zone_id     = zone_id;
	s.instance_id = instance_id;
	s.is_static   = is_static;
	s.reason      = reason;
	s.admin       = admin;
	s.boot_token  = EQ::Util::UUID::Generate().ToString();
	const auto& b = g_hosts.StartBoot(*host, s, NowMs());
	Send(b.conn, hh::ZoneStartJson(s), b.request_id);
	LogInfo(
		"Zone hosts: booting [{}] ({}) on host [{}] (boot [{:#x}], {}, {} free slots before it)",
		ZoneText(s.zone, instance_id), zone_id, b.host, b.id, hh::StartReasonName(reason),
		g_hosts.FreeSlots(*host) + 1
	);
	Tell(admin, fmt::format("Zone [{}] booting on host [{}]", ZoneText(s.zone, instance_id), b.host));
	return b.id;
}

void ZoneUp(uint32 zone_id, uint32 instance_id)
{
	if (auto b = g_hosts.ZoneUp(zone_id, instance_id)) {
		LogInfo(
			"Zone hosts: [{}] is up on host [{}] (boot [{:#x}], {} ms)", ZoneText(b->zone, b->instance_id), b->host, b->id,
			NowMs() - b->started_ms
		);
	}
}

void Process()
{
	for (const auto& b : g_hosts.Expire(NowMs())) {
		LogWarning(
			"Zone hosts: boot [{:#x}] of [{}] on host [{}] not up after [{}] s: forgotten (its players wait for "
			"World:ZoneAutobootTimeoutMS)", b.id, ZoneText(b.zone, b.instance_id), b.host, hh::kBootKeepMs / 1000
		);
	}
}

std::vector<std::string> StatusLines()
{
	RefreshPlayers();
	std::vector<std::string> out;
	for (const auto& [conn, h] : g_hosts.Hosts()) {
		std::string zones;
		for (const auto& z : h.zones) {
			zones += (zones.empty() ? "" : " ") + ZoneText(z.zone, z.instance_id) + ":" + std::to_string(z.port);
		}
		out.push_back(fmt::format(
			"Host {} :: {} of {} zones, {} free slots :: load {:.1f} :: {}{}", h.hello.host, h.zones.size(),
			h.hello.max_zones, g_hosts.FreeSlots(h), g_hosts.Load(h), h.accepting ? "accepting" : "draining",
			zones.empty() ? "" : " :: " + zones
		));
	}
	return out;
}

bool SetPlacement(const json& body, std::string& why)
{
	hs::placement::Push p;
	if (!hs::placement::ParsePush(body, p, why)) {
		return false;
	}
	size_t isolated = 0, pinned = 0;
	for (const auto& z : p.zones) {
		isolated += z.isolated ? 1 : 0;
		pinned += (z.pinned || z.is_static) ? 1 : 0;
	}
	g_hosts.SetIsolationHosts(p.isolation_hosts);
	g_hosts.SetPreferredHosts(p.prefer); // H5-8: a rolling restart's new release first
	g_hosts.SetReservedSlots(p.reserve); // H5-8: and the room its moves need on their target
	for (const auto& name : p.draining) {
		if (const auto* h = g_hosts.Find(name); h && h->accepting) {
			g_hosts.SetAccepting(h->conn, false); // the host's own metrics say the same within 5 s
		}
	}
	// logged when the summary changes (hs-control pushes every 60 s and at each change of a row)
	static std::string last;
	auto summary = fmt::format(
		"[{}] zones ([{}] isolated, [{}] pinned or static), isolation hosts [{}], draining [{}], preferred [{}], "
		"reserved [{}]", p.zones.size(), isolated, pinned, fmt::join(p.isolation_hosts, ","), fmt::join(p.draining, ","),
		fmt::join(p.prefer, ","), [&p] {
			std::string out;
			for (const auto& [host, n] : p.reserve) {
				out += (out.empty() ? "" : ",") + host + ":" + std::to_string(n);
			}
			return out;
		}()
	);
	if (summary != last) {
		LogInfo("Zone hosts: placement from hs-control: {}", summary);
		last = std::move(summary);
	}
	g_placement = std::move(p);
	return true;
}

json PlacementJson()
{
	auto j = hs::placement::PushJson(g_placement);
	j.erase("op");
	return j;
}

bool StopZone(const std::string& host, const std::string& zone, uint32 instance_id, const std::string& kind,
              const std::string& admin, std::string& why)
{
	const uint64 conn = ConnOf(host);
	if (!conn) {
		why = "no zone host [" + host + "] is connected";
		return false;
	}
	hh::ZoneCommand c;
	c.zone        = zone;
	c.zone_id     = ZoneID(zone);
	c.instance_id = instance_id;
	c.kind        = kind.empty() ? "shutdown" : kind;
	const auto body = hh::ZoneCommandJson(hh::op::kZoneStop, c);
	hh::ZoneCommand check;
	if (!hh::ParseZoneCommand(body, check, why)) {
		return false;
	}
	const uint32 request_id = g_next_request++;
	g_requests[request_id]  = Request{conn, hh::op::kZoneStop, host, admin};
	Send(conn, body, request_id);
	LogInfo("Zone hosts: zone.stop of [{}] ({}) sent to host [{}]", ZoneText(zone, instance_id), c.kind, host);
	return true;
}

bool HostCommand(const std::string& host, const std::string& op, const hh::HostCommand& command,
                 const std::string& admin, std::string& why)
{
	const uint64 conn = ConnOf(host);
	if (!conn) {
		why = "no zone host [" + host + "] is connected";
		return false;
	}
	const auto      body = hh::HostCommandJson(op, command);
	hh::HostCommand check;
	if (!hh::ParseHostCommand(op, body, check, why)) {
		return false;
	}
	if (op == hh::op::kHostDrain || op == hh::op::kHostShutdown) {
		g_hosts.SetAccepting(conn, false); // no new boots go there while the answer is on its way
	}
	else if (op == hh::op::kHostUndrain) {
		g_hosts.SetAccepting(conn, true);
	}
	const uint32 request_id = g_next_request++;
	g_requests[request_id]  = Request{conn, op, host, admin};
	Send(conn, body, request_id);
	LogInfo("Zone hosts: [{}] sent to host [{}]", op, host);
	return true;
}

} // namespace WorldZoneHosts
