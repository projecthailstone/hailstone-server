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
#include "world/world_control_link.h"

#include "common/content_audit.h"
#include "common/content_feed.h"
#include "common/hs_audit.h"
#include "common/hs_build_id.h"
#include "common/hs_content_invalidate.h"
#include "common/hs_reload_generation.h"
#include "common/eqemu_logsys.h"
#include "common/hs_control_protocol.h"
#include "common/hs_placement.h"
#include "common/hailstone/server_management.h"
#include "common/net/servertalk_server_connection.h"
#include "common/server_reload_types.h"
#include "common/servertalk.h"
#include "common/timer.h"
#include "common/version.h"
#include "common/hs_live_ops.h"
#include "common/rulesys.h"
#include "common/strings.h"
#include <chrono>
#include "world/clientlist.h"
#include "world/cliententry.h"
#include "world/dynamic_zone_manager.h"
#include "world/shared_task_manager.h"
#include "world/world_cluster.h"
#include "world/world_content_feed.h"
#include "world/worlddb.h"
#include "world/zone_host_link.h"
#include "world/zonelist.h"
#include "world/zoneserver.h"

#include "fmt/format.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <map>
#include <set>

namespace WorldControlLink {

namespace {

namespace proto = hs::control::protocol;
using nlohmann::json;

std::shared_ptr<EQ::Net::ServertalkServerConnection> g_connection;

// In-game Server Management requests waiting for hs-control (slice N8c), by the envelope's request id.
struct PendingManagement {
	uint32                     character_id = 0;
	hs::management::Action     action       = hs::management::Action::Open;
	uint32                     id           = 0; // the window's request id
	uint32                     sent_ms      = 0; // Timer::GetCurrentTime() when sent
};
std::map<uint32, PendingManagement> g_management;
uint32                              g_next_management = 1;
constexpr uint32                    kManagementTimeoutMs = 30000; // the window gives up after 10 s
hs::management::ControlAnswers      g_control_answers;                // does this hs-control answer ingame.policy
uint32                                               g_release_caps = 0xffffffffu; // release.caps (D5-6a)
std::string                                          g_zones_signature;
Timer                                                g_zones_timer(2000);

// The build id every binary carries (common/hs_build_id.h, D5-1): a release's commit, else the short git sha.
std::string Build()
{
	return hs::BuildId();
}

void Send(
	const std::shared_ptr<EQ::Net::ServertalkServerConnection>& connection,
	uint16                                                      opcode,
	proto::Status                                               status,
	uint32                                                      request_id,
	const json&                                                 body
)
{
	if (!connection) {
		return;
	}
	proto::Envelope e;
	e.status     = static_cast<uint16_t>(status);
	e.request_id = request_id;
	e.json       = proto::Dump(body);
	std::string bytes, error;
	if (!proto::Encode(e, bytes, &error)) {
		LogError("hs-control link: [{}] not sent: {}", body.value("op", std::string("?")), error);
		return;
	}
	EQ::Net::DynamicPacket p;
	p.PutData(0, bytes.data(), bytes.size());
	connection->Send(opcode, p);
}

void Event(const json& body)
{
	Send(g_connection, ServerOP_HsControlEvent, proto::Status::Ok, 0, body);
}

std::string SetHex(uint64 set)
{
	return fmt::format("{:016x}", set);
}

json ZonesJson()
{
	json zones = json::array();
	for (const auto& z : ZSList::Instance()->getZoneServerList()) {
		zones.push_back(json{
			{"id", z->GetID()},
			{"short_name", z->GetZoneID() ? std::string(z->GetZoneName()) : std::string()},
			{"zone_id", z->GetZoneID()},
			{"instance", z->GetInstanceID()},
			{"players", z->NumPlayers()},
			{"port", z->GetCPort()},
			{"booting", z->IsBootingUp()},
		});
	}
	return zones;
}

json Hello()
{
	const auto& feed = hs::content::Feed::Instance();
	return json{
		{"op", proto::op::kHello},
		{"build", Build()},
		{"feed_set", SetHex(feed.SetId())},
		{"feed_version", feed.Version()},
		{"feed_on", WorldContentFeed::On()},
		{"zones", ZonesJson()},
		// The highest version world confirmed for hs-control's content.published (M4a): world serves this version,
		// so every publish journaled up to it is adopted. Not proof that the zones were invalidated (they were not
		// told while world was down): hs-control re-sends every pending change set at each hello all the same.
		{"last_published", feed.Version()},
	};
}

// --- Requests ---

// release.caps (slice D5-6a, hot-patch-ops.md 4.1 rule 3): the mask of the bits every running release can answer.
void ReleaseCaps(const json& body, const std::function<void(proto::Status, json)>& reply)
{
	if (!body.contains("caps") || !body["caps"].is_number_unsigned() || body["caps"].get<uint64_t>() > 0xffffffffu) {
		reply(proto::Status::Refused, json{{"op", proto::op::kReleaseCaps}, {"message", "caps must be a 32-bit unsigned mask"}});
		return;
	}
	const auto caps = static_cast<uint32>(body["caps"].get<uint64_t>());
	if (caps != g_release_caps) {
		LogInfo("hs-control link: new logins are offered caps in [{:#x}] only (was [{:#x}]; releases {})", caps, g_release_caps,
			body.contains("releases") ? body["releases"].dump() : std::string("[]"));
	}
	g_release_caps = caps;
	reply(proto::Status::Ok, json{{"op", proto::op::kReleaseCaps}, {"caps", caps}});
}

// caps.held (slice D5-6a, hot-patch-ops.md 4.1 rule 5): per bit, the live sessions (zoning or in a zone) holding it.
void CapsHeld(const std::function<void(proto::Status, json)>& reply)
{
	std::vector<ClientListEntry*> entries;
	ClientList::Instance()->GetClients("", entries);
	std::map<int, int> bits;
	int                sessions = 0;
	int                unknown  = 0; // rebuilt from a zone's report after a world restart: caps not known yet
	for (auto* e : entries) {
		if (!e || (e->Online() != CLE_Status::Zoning && e->Online() != CLE_Status::InZone)) {
			continue;
		}
		++sessions;
		if (!e->HailstoneCapsKnown()) {
			++unknown;
			continue;
		}
		for (int b = 0; b < 32; ++b) {
			if (e->HailstoneCaps() & (1u << b)) {
				++bits[b];
			}
		}
	}
	json bits_j = json::object();
	for (const auto& [b, n] : bits) {
		bits_j[std::to_string(b)] = n;
	}
	reply(proto::Status::Ok, json{{"op", proto::op::kCapsHeld}, {"bits", bits_j}, {"sessions", sessions}, {"unknown", unknown}});
}

using Replier = std::function<void(proto::Status status, json body)>;

void ContentStatus(const Replier& reply)
{
	const auto& feed = hs::content::Feed::Instance();
	reply(proto::Status::Ok, json{
		{"op", proto::op::kContentStatus},
		{"text", WorldContentFeed::StatusText()},
		{"set", SetHex(feed.SetId())},
		{"version", feed.Version()},
		{"on", WorldContentFeed::On()},
		{"loaded", feed.Loaded()},
		{"applying", WorldContentFeed::Applying()},
	});
}

void ContentApply(const json& body, const Replier& reply)
{
	proto::Actor actor;
	std::string  error;
	if (!proto::ParseActor(body, actor, error)) {
		reply(proto::Status::Refused, json{{"op", proto::op::kContentApply}, {"message", error}});
		return;
	}
	std::string note;
	if (auto it = body.find("note"); it != body.end() && it->is_string()) {
		note = it->get<std::string>().substr(0, 200);
	}
	hs::content::AuditActor a;
	a.source     = actor.source;
	a.admin_id   = actor.admin_id;
	a.name       = actor.name;
	a.role       = actor.role;
	a.request_id = actor.request_id;

	LogInfo("Content apply requested by hs-control admin [{}] ({})", actor.name, actor.source);
	WorldContentFeed::RequestApply(
		hs::content::ApplyKind::Apply,
		"hs-control:" + actor.name,
		note,
		a,
		[reply](const WorldContentFeed::Result& r) {
			const auto status = r.ok ? proto::Status::Ok : r.busy ? proto::Status::Refused : proto::Status::Failed;
			reply(status, json{
				{"op", proto::op::kContentApply},
				{"ok", r.ok},
				{"changed", r.changed},
				{"written", r.written},
				{"busy", r.busy},
				{"message", r.message},
				{"set", SetHex(r.set_id)},
				{"version", r.version},
			});
		}
	);
}

void QuestsReload(const json& body, const Replier& reply)
{
	proto::QuestReload req;
	std::string        error;
	if (!proto::ParseQuestReload(body, req, error)) {
		reply(proto::Status::Refused, json{{"op", proto::op::kQuestsReload}, {"message", error}});
		return;
	}
	const auto type = req.reset_timers ? ServerReload::Type::QuestsTimerReset : ServerReload::Type::Quests;
	if (req.all) {
		ZSList::Instance()->SendServerReload(type, nullptr);
		reply(proto::Status::Ok, json{
			{"op", proto::op::kQuestsReload},
			{"zones", "*"},
			{"sent", ZSList::Instance()->getZoneServerList().size()},
			{"not_running", json::array()},
		});
		return;
	}
	// Each named zone's servers only (instances included), through the same reload request #reload uses.
	size_t sent = 0;
	json   missing = json::array();
	for (const auto& name : req.zones) {
		bool found = false;
		for (const auto& z : ZSList::Instance()->getZoneServerList()) {
			if (!z->GetZoneID() || name != z->GetZoneName()) {
				continue;
			}
			ServerReload::Request r;
			r.type           = type;
			r.zone_server_id = z->GetID();
			ZSList::Instance()->SendServerReload(type, reinterpret_cast<uchar*>(&r));
			found = true;
			++sent;
		}
		if (!found) {
			missing.push_back(name);
		}
	}
	reply(proto::Status::Ok, json{
		{"op", proto::op::kQuestsReload},
		{"zones", req.zones},
		{"sent", sent},
		{"not_running", missing},
	});
}

// content.published (slice M4a): hs-control committed one or more publishes. Adopt the journal they wrote (RunApply
// kind adopt on the apply worker, then Feed::Adopt here, which tells the zones the feed's version as an apply does),
// then send every zone one ServerOP_HsContentInvalidate for what changed outside the feed, repop the zones asked
// for, and tell the GMs in one line. The reply comes once all of that is sent; hs-control keeps the change sets
// pending until an ok one (management.md "Delivery is persisted"), so a re-send must be harmless: adopting a version
// world already serves changes nothing, and the reloads are idempotent.
void ContentPublished(const json& body, const Replier& reply)
{
	proto::Published published;
	std::string      error;
	if (!proto::ParsePublished(body, published, error)) {
		reply(proto::Status::Refused, json{{"op", proto::op::kContentPublished}, {"message", error}});
		return;
	}
	LogInfo(
		"Content published through hs-control: version [{}], [{}] change sets; adopting the journal",
		published.version,
		published.changesets.size()
	);

	WorldContentFeed::AdoptJournal(
		"hs-control",
		[reply, published](const WorldContentFeed::Result& r) {
			namespace inv = hs::content::invalidate;

			// what changed outside the feed: the tables are committed whatever the adopt made of the journal
			inv::Invalidate invalidate;
			invalidate.version     = std::max(published.version, r.version);
			invalidate.reload_mask = published.reload_mask;
			invalidate.npc_types   = published.npc_types;
			invalidate.spawn_groups = published.spawn_groups;
			// the publishes' GTID position (D5-13): a zone reading content from a replica waits for it
			invalidate.gtid         = published.gtid;
			if (published.quests) {
				invalidate.flags |= inv::kFlagQuests;
			}
			if (published.reset_quest_timers) {
				invalidate.flags |= inv::kFlagResetTimers;
			}

			// world's own copies of what zones reload (as ZSList::SendServerReload does for these types)
			if (published.reload_mask & (1ull << ServerReload::Type::Tasks)) {
				SharedTaskManager::Instance()->LoadTaskData();
			}
			if (published.reload_mask & (1ull << ServerReload::Type::DzTemplates)) {
				dynamic_zone_manager.LoadTemplates();
			}

			// one packet per zone server: a zone the publish repops gets the repop flag, so it repops at the end of
			// its invalidation, after the reloads (a separate WorldRepop could run first and spawn NPCs with the old
			// loot and caches)
			auto with_repop = invalidate;
			with_repop.flags |= inv::kFlagRepop;
			// format 2 (with the position) only to zones that speak servertalk 2 (D5-13); an older zone gets format 1
			// without it, which it reads (a rolling patch's overlap)
			auto old_plain = invalidate;
			auto old_repop = with_repop;
			old_plain.gtid.clear();
			old_repop.gtid.clear();
			std::string bytes, repop_bytes, old_bytes, old_repop_bytes, why;
			const bool  encoded = inv::Encode(invalidate, bytes, &why) && inv::Encode(with_repop, repop_bytes, &why) &&
				inv::Encode(old_plain, old_bytes, &why) && inv::Encode(old_repop, old_repop_bytes, &why);
			if (!encoded) {
				LogError("Content invalidation not sent: {}", why);
			}

			// D5-8 (hot-patch-ops.md 9.2): the invalidation is numbered like a reload, its bytes and repop zones kept
			// in hs_reload_generations, so a zone that moves meanwhile runs it on its new host
			uint64 generation = 0;
			if (encoded && (!invalidate.Empty() || !published.repop_zones.empty())) {
				hs::reload_gen::Row row;
				row.type    = hs::reload_gen::kContentInvalidate;
				row.by      = "hs-control";
				row.payload = bytes;
				for (const auto& name : published.repop_zones) {
					row.repop_zones += (row.repop_zones.empty() ? "" : ",") + name;
				}
				generation = ZSList::Instance()->NumberReload(row);
			}

			size_t sent     = 0;
			size_t repopped = 0;
			std::set<std::string> found;
			for (const auto& z : ZSList::Instance()->getZoneServerList()) {
				const bool repop = z->GetZoneID() && std::find(
					published.repop_zones.begin(),
					published.repop_zones.end(),
					std::string(z->GetZoneName())
				) != published.repop_zones.end();
				if (!encoded || (!repop && invalidate.Empty())) {
					continue;
				}
				const bool  gtid_ok = z->PeerServertalk() >= inv::kGtidServertalk;
				const auto& b       = repop ? (gtid_ok ? repop_bytes : old_repop_bytes) : (gtid_ok ? bytes : old_bytes);
				if (generation && z->PeerServertalk() >= hs::reload_gen::kServertalk) {
					const auto   numbered = hs::reload_gen::EncodeInvalidate(generation, b);
					ServerPacket pack(ServerOP_HsReloadGeneration, static_cast<uint32>(numbered.size()));
					memcpy(pack.pBuffer, numbered.data(), numbered.size());
					z->SendPacket(&pack);
				}
				else {
					ServerPacket pack(ServerOP_HsContentInvalidate, static_cast<uint32>(b.size()));
					memcpy(pack.pBuffer, b.data(), b.size());
					z->SendPacket(&pack);
				}
				++sent;
				if (repop) {
					found.insert(z->GetZoneName());
					++repopped;
				}
			}
			if (sent) {
				LogInfo(
					"Content invalidation sent to [{}] zone servers ([{}] of them repop): {}",
					sent,
					repopped,
					inv::Describe(invalidate)
				);
			}
			json not_running = json::array();
			for (const auto& name : published.repop_zones) {
				if (!found.contains(name)) {
					not_running.push_back(name);
				}
			}

			const bool live = r.ok && (published.version == 0 || r.version >= published.version);
			std::string message = r.message;
			if (r.ok && !live) {
				message = fmt::format(
					"{} (world serves version {}, below the published version {}: the journal was not adopted)",
					r.message,
					r.version,
					published.version
				);
			}
			if (live) {
				const auto line = published.summary.empty() ? proto::PublishedSummary(published, r.version)
				                                            : published.summary;
				ZSList::Instance()->SendEmoteMessageRaw(0, 0, AccountStatus::GMAdmin, Chat::Yellow, line.c_str());
				LogInfo("Content published: {}", line);
			}
			else {
				LogError("Content published through hs-control, not live: {}", message);
			}

			reply(live ? proto::Status::Ok : proto::Status::Failed, json{
				{"op", proto::op::kContentPublished},
				{"ok", live},
				{"changed", r.changed},
				{"message", message},
				{"set", SetHex(r.set_id)},
				{"version", r.version},
				{"changesets", published.changesets},
				{"sent", sent},
				{"repopped", repopped},
				{"not_running", not_running},
			});
		}
	);
}

// The answer for one character's in-game Server Management request, to the zone that character is in now.
void ManagementToZone(uint32 character_id, const hs::management::Reply& reply)
{
	auto cle = ClientList::Instance()->FindCLEByCharacterID(character_id);
	if (!cle || !cle->Server()) {
		return; // gone or between zones: the window times out and asks again
	}
	// Zero is reserved for a server-originated command. The management
	// window rejects zero ids on both its binary and JSON paths.
	if (!reply.id) {
		cle->Server()->SendEmoteMessageRaw(cle->name(), 0, 0, 15, ("Hotpatch: " + reply.text).c_str());
		return;
	}
	const std::string text = proto::Dump(hs::management::ReplyJson(reply));
	if (text.size() > kServerHailstoneManagementMaxJson) {
		LogError("hs-control link: an ingame.policy answer of [{}] bytes is too large for a zone", text.size());
		return;
	}
	ServerPacket pack(ServerOP_HailstoneManagement, sizeof(ServerHailstoneManagement_Struct) + text.size());
	auto s          = reinterpret_cast<ServerHailstoneManagement_Struct*>(pack.pBuffer);
	s->character_id = character_id;
	s->json_size    = static_cast<uint32>(text.size());
	strn0cpy(s->character, cle->name(), sizeof(s->character));
	memcpy(pack.pBuffer + sizeof(ServerHailstoneManagement_Struct), text.data(), text.size());
	cle->Server()->SendPacket(&pack);
}

void ManagementUnavailable(uint32 character_id, hs::management::Action action, uint32 id, const std::string& why)
{
	hs::management::Reply r;
	r.action = action;
	r.id     = id;
	r.status = hs::management::Status::Unavailable;
	r.text   = why;
	ManagementToZone(character_id, r);
}

uint32 NowMs()
{
	return Timer::GetCurrentTime();
}

// Opaque selectors live only in this world. The dashboard never receives the play session.
struct Selection {
	hs::live::Target target;
	std::string key;
	uint32 seen;
};
struct PendingAction {
	uint32 server, sent;
	Replier reply;
};
std::map<uint32, Selection> selections;
std::map<uint32, PendingAction> actions;
uint32 action_id = 0;

hs::live::Target Current(ClientListEntry* c)
{
	auto* server = c->Server();
	return {c->CharID(), c->zone(), c->instance(), server ? server->GetID() : 0,
		c->HailstoneSessionCharacter() == c->CharID() ? c->HailstoneSession() : 0};
}

void Players(const json& body, const Replier& reply)
{
	std::vector<ClientListEntry*> entries;
	ClientList::Instance()->GetClients("", entries);
	const auto query = Strings::ToLower(body.value("q", std::string()));
	entries.erase(std::remove_if(entries.begin(), entries.end(), [&](auto* c) {
		return !c || !c->CharID() || (c->Online() != CLE_Status::InZone && c->Online() != CLE_Status::Zoning) ||
			Strings::ToLower(std::string(c->name())).find(query) == std::string::npos;
	}), entries.end());
	std::sort(entries.begin(), entries.end(), [](auto* a, auto* b) { return a->CharID() < b->CharID(); });
	json rows = json::array();
	for (size_t i = body.value("offset", 0u); i < entries.size() && rows.size() < 50; ++i) {
		auto* c = entries[i];
		auto t = Current(c);
		std::string key;
		if (body.value("manage", false) && c->Admin() == 0 && c->Online() == CLE_Status::InZone && t.Matches(t)) {
			static uint64 serial = std::chrono::system_clock::now().time_since_epoch().count();
			auto& slot = selections[t.character];
			if (!slot.target.Matches(t)) slot = {t, std::to_string(++serial), NowMs()};
			slot.seen = NowMs();
			key = slot.key;
		}
		rows.push_back({{"id", t.character}, {"name", c->name()}, {"level", c->level()},
			{"zone", t.zone}, {"instance", t.instance}, {"state", c->Online() == CLE_Status::InZone ? "in zone" : "zoning"},
			{"selection", key}});
	}
	reply(proto::Status::Ok, {{"rows", rows}, {"total", entries.size()}});
}

void PlayerAction(const json& body, const Replier& reply)
{
	const auto id = body.value("id", 0u);
	auto it = selections.find(id);
	auto* c = ClientList::Instance()->FindCLEByCharacterID(id);
	if (it == selections.end() || it->second.key != body.value("selection", std::string()) ||
		NowMs() - it->second.seen > 60000 || !c || c->Online() != CLE_Status::InZone ||
		c->Admin() != 0 || !it->second.target.Matches(Current(c))) {
		reply(proto::Status::Refused, {{"message", "Player changed sessions or zones. Refresh the roster."}});
		return;
	}
	const auto t = it->second.target;
	selections.erase(it);
	const auto rid = ++action_id;
	actions.emplace(rid, PendingAction{t.server, NowMs(), reply});
	WorldCluster::SendBody(c->Server(), {{"op", "player.action"}, {"serial", rid},
		{"id", id}, {"zone", t.zone}, {"instance", t.instance}, {"server", t.server}, {"session", t.session},
		{"action", body.at("action")}, {"message", body.at("message")}});
}

void Rules(const Replier& reply)
{
	auto* manager = RuleManager::Instance();
	std::vector<std::string> names;
	manager->ListRules("", names);
	json values = json::object();
	// Never return free-form strings (paths, keys or third-party configuration).
	const auto count = RuleManager::IntRuleCount + RuleManager::RealRuleCount + RuleManager::BoolRuleCount;
	for (int i = 0; i < count && i < static_cast<int>(names.size()); ++i) {
		std::string value;
		if (manager->GetRule(names[i], value)) values[names[i]] = value;
	}
	reply(proto::Status::Ok, {{"id", manager->GetActiveRulesetID()}, {"name", manager->GetActiveRuleset()}, {"values", values}});
}

// Every waiting request answered Unavailable (the link dropped or was replaced: hs-control never answers them).
void FailManagement(const std::string& why)
{
	auto pending = std::move(g_management);
	g_management.clear();
	for (const auto& [rid, p] : pending) {
		ManagementUnavailable(p.character_id, p.action, p.id, why);
	}
}

// hs-control's answer to an ingame.policy request.
void HandleReply(const proto::Envelope& envelope, const json& body, const std::string& op)
{
	const auto it = g_management.find(envelope.request_id);
	if (it == g_management.end() || op != (it->second.id ? proto::op::kIngamePolicy : proto::op::kDeployRequest)) {
		LogInfo("hs-control link: a reply to request [{}] ([{}]) was dropped", envelope.request_id, op);
		return;
	}
	const auto pending = it->second;
	g_management.erase(it);
	if (!pending.id) {
		ManagementUnavailable(pending.character_id, pending.action, 0, body.value("message", "No deployment response."));
		return;
	}
	g_control_answers.Answered();
	if (static_cast<proto::Status>(envelope.status) != proto::Status::Ok) {
		LogWarning("hs-control link: ingame.policy {}: {}", proto::StatusName(static_cast<proto::Status>(envelope.status)), body.value("message", std::string()));
		ManagementUnavailable(
			pending.character_id, pending.action, pending.id,
			static_cast<proto::Status>(envelope.status) == proto::Status::UnknownOp
				? "Server Management is unavailable: this hs-control does not answer it."
				: "Server Management is unavailable: hs-control could not answer."
		);
		return;
	}
	hs::management::Reply reply;
	std::string           error;
	if (!body.contains("reply") || !hs::management::ReplyFromJson(body["reply"], reply, error) || reply.id != pending.id ||
		reply.action != pending.action) {
		LogWarning("hs-control link: an ingame.policy reply was not usable: {}", error.empty() ? "it names another request" : error);
		ManagementUnavailable(pending.character_id, pending.action, pending.id, "Server Management is unavailable: hs-control could not answer.");
		return;
	}
	ManagementToZone(pending.character_id, reply);
}

void HandleRequest(
	const std::shared_ptr<EQ::Net::ServertalkServerConnection>& connection,
	const proto::Envelope&                                      envelope,
	const json&                                                 body,
	const std::string&                                          op
)
{
	// the reply goes to the connection that asked, if it is still the link (a replaced link's requests are dropped)
	std::weak_ptr<EQ::Net::ServertalkServerConnection> weak = connection;
	const uint32 id = envelope.request_id;
	Replier reply   = [weak, id, op](proto::Status status, json answer) {
		auto c = weak.lock();
		if (!c || c != g_connection) {
			return;
		}
		answer["op"] = op;
		Send(c, ServerOP_HsControlReply, status, id, answer);
	};

	if (op == proto::op::kContentStatus) {
		ContentStatus(reply);
	}
	else if (op == proto::op::kContentApply) {
		ContentApply(body, reply);
	}
	else if (op == proto::op::kQuestsReload) {
		QuestsReload(body, reply);
	}
	else if (op == proto::op::kContentPublished) {
		ContentPublished(body, reply);
	}
	else if (op == proto::op::kZonesList) {
		reply(proto::Status::Ok, json{{"op", proto::op::kZonesList}, {"zones", ZonesJson()}});
	}
	else if (op == hs::cluster::op::kWorldHandover) {
		WorldCluster::Handover(body, reply); // W5-3 (world-ha.md 3.6, hot-patch-ops.md 8.2 R-W1)
	}
	else if (op == proto::op::kReleaseCaps) {
		ReleaseCaps(body, reply);
	}
	else if (op == proto::op::kCapsHeld) {
		CapsHeld(reply);
	}
	else if (op == "players.list") {
		Players(body, reply);
	}
	else if (op == "players.action") {
		PlayerAction(body, reply);
	}
	else if (op == "rules.list") {
		Rules(reply);
	}
	else if (op == proto::op::kResumeMetrics) {
		reply(proto::Status::Ok, WorldCluster::ResumeMetricsJson()); // C5-8
	}
	else if (op == hs::placement::kOpPlacement) {
		// H5-7 (zone-hosts.md 6.3): hs-control's placement for the zone hosts' boots
		std::string why;
		if (WorldZoneHosts::SetPlacement(body, why)) {
			reply(proto::Status::Ok, json{{"op", op}, {"zones", body.contains("zones") ? body["zones"].size() : 0}});
		}
		else {
			reply(proto::Status::Refused, json{{"op", op}, {"message", why}});
		}
	}
	else {
		LogWarning("hs-control link: unknown op [{}]", op);
		reply(proto::Status::UnknownOp, json{{"op", op}, {"message", "unknown op"}});
	}
}

void OnMessage(
	const std::shared_ptr<EQ::Net::ServertalkServerConnection>& connection,
	uint16                                                      opcode,
	EQ::Net::Packet&                                            p
)
{
	if (WorldCluster::HandingOver()) { // W5-3: this world is leaving; the next leader answers
		return;
	}
	if (opcode == ServerOP_HsControlReply) {
		proto::Envelope envelope;
		json            body;
		std::string     op, error;
		if (!proto::Decode(p.Data(), p.Length(), envelope, body, op, error)) {
			LogWarning("hs-control link: reply dropped: {}", error);
			return;
		}
		HandleReply(envelope, body, op);
		return;
	}
	if (opcode != ServerOP_HsControlRequest) {
		if (opcode != ServerOP_KeepAlive) {
			LogWarning("hs-control link: opcode [{:#06x}] ignored", opcode);
		}
		return;
	}
	proto::Envelope envelope;
	json            body;
	std::string     op, error;
	if (!proto::Decode(p.Data(), p.Length(), envelope, body, op, error)) {
		LogWarning("hs-control link: request dropped: {}", error);
		return;
	}
	HandleRequest(connection, envelope, body, op);
}

} // namespace

void SetConnection(std::shared_ptr<EQ::Net::ServertalkServerConnection> connection)
{
	if (g_connection && g_connection != connection) {
		LogInfo("hs-control link: a new HsControl connection replaces the one from [{}]", g_connection->GetUUID());
		if (auto h = g_connection->Handle()) {
			h->Disconnect();
		}
	}
	if (g_connection != connection) {
		FailManagement(hs::management::kUnavailableMessage); // the old connection's requests are never answered
		g_control_answers.Connected();
	}
	g_connection = connection;
	if (!g_connection) {
		return;
	}
	std::weak_ptr<EQ::Net::ServertalkServerConnection> weak = g_connection;
	g_connection->OnMessage([weak](uint16 opcode, EQ::Net::Packet& p) {
		auto c = weak.lock();
		if (c && c == g_connection) {
			OnMessage(c, opcode, p);
		}
	});
	g_zones_signature = proto::Dump(ZonesJson());
	Event(Hello());
}

void RemoveConnection(std::shared_ptr<EQ::Net::ServertalkServerConnection> connection)
{
	if (g_connection && connection && g_connection->GetUUID() == connection->GetUUID()) {
		g_connection.reset();
		LogInfo("hs-control link: disconnected");
		FailManagement(hs::management::kUnavailableMessage);
	}
}

void ForwardManagement(ZoneServer* from, const ServerPacket* pack)
{
	if (!from || !pack || pack->size < sizeof(ServerHailstoneManagement_Struct)) {
		return;
	}
	const auto s = reinterpret_cast<const ServerHailstoneManagement_Struct*>(pack->pBuffer);
	if (s->json_size > kServerHailstoneManagementMaxJson || pack->size != sizeof(ServerHailstoneManagement_Struct) + s->json_size) {
		LogWarning("hs-control link: a Server Management request of size [{}] from a zone was dropped", pack->size);
		return;
	}
	const auto j = json::parse(
		std::string_view(reinterpret_cast<const char*>(pack->pBuffer + sizeof(ServerHailstoneManagement_Struct)), s->json_size),
		nullptr, false
	);
	hs::management::Request request;
	std::string             error;
	const bool deploy = j.is_object() && j.contains("deploy");
	if (deploy) {
		auto* cle = ClientList::Instance()->FindCLEByCharacterID(s->character_id);
		if (!cle || cle->Server() != from || cle->AccountID() != s->account_id) {
			ManagementUnavailable(s->character_id, request.action, 0, "Character or account changed. Try again.");
			return;
		}
	} else if (j.is_discarded() || !hs::management::RequestFromJson(j, request, error)) {
		LogWarning("hs-control link: a Server Management request from a zone was dropped: {}", j.is_discarded() ? "not JSON" : error);
		return;
	}
	const std::string character(s->character, strnlen(s->character, sizeof(s->character)));
	const std::string zone_name(s->zone, strnlen(s->zone, sizeof(s->zone)));
	if (!g_connection || !g_connection->Handle()) {
		ManagementUnavailable(s->character_id, request.action, request.id, hs::management::kUnavailableMessage);
		return;
	}
	if (g_control_answers.Silent()) {
		ManagementUnavailable(s->character_id, request.action, request.id, hs::management::kOldControlMessage);
		return;
	}
	if (g_management.size() >= 1000) {
		hs::management::Reply r;
		r.action = request.action;
		r.id     = request.id;
		r.status = hs::management::Status::Busy;
		r.text   = "Server Management is busy. Try again.";
		ManagementToZone(s->character_id, r);
		return;
	}
	std::string account;
	if (auto cle = ClientList::Instance()->FindCLEByCharacterID(s->character_id)) {
		account = cle->AccountName();
	}
	uint32 rid = g_next_management++;
	if (rid == 0) {
		rid = g_next_management++;
	}
	g_management[rid] = PendingManagement{s->character_id, request.action, request.id, NowMs()};
	Send(
		g_connection, ServerOP_HsControlRequest, proto::Status::Ok, rid,
		json{
			{"op", deploy ? proto::op::kDeployRequest : proto::op::kIngamePolicy},
			{"request", deploy ? j : hs::management::RequestJson(request)},
			{"account_id", s->account_id},
			{"account", account},
			{"character_id", s->character_id},
			{"character", character},
			{"status", static_cast<int>(s->status)},
			{"zone", zone_name},
		}
	);
}

void AuditZoneReload(ZoneServer* from, const ServerReload::Request& request)
{
	const auto type = static_cast<ServerReload::Type>(request.type);
	if ((type != ServerReload::Type::Quests && type != ServerReload::Type::QuestsTimerReset) || !request.gm_name[0]) {
		return;
	}
	const std::string gm = request.gm_name;

	hs::content::AuditActor actor;
	actor.source = "world";
	actor.name   = gm;
	if (auto cle = ClientList::Instance()->FindCharacter(gm.c_str())) {
		actor.admin_id = cle->AccountID();
		actor.name     = fmt::format("{} ({})", cle->AccountName(), gm);
		actor.role     = fmt::format("status {}", cle->Admin());
	}

	// a local reload names the zone server that asked (zone_server_id is its own)
	std::string zones = "*";
	if (request.zone_server_id) {
		zones = from && from->GetZoneID() ? std::string(from->GetZoneName())
		                                  : fmt::format("zone server {}", request.zone_server_id);
	}

	std::string error;
	const auto  entry = hs::content::QuestReloadAuditEntry(actor, zones, type == ServerReload::Type::QuestsTimerReset);
	if (!hs::audit::Write(content_db, entry, &error)) {
		LogError("Audit row [quests.reload] by [{}] not written: {}", actor.name, error);
	}
}

bool Connected()
{
	return g_connection != nullptr;
}

void Start()
{
	WorldContentFeed::SetVersionListener([](uint64 set_id, uint32 version, const std::string& by) {
		Event(json{
			{"op", proto::op::kFeedVersion},
			{"set", SetHex(set_id)},
			{"version", version},
			{"on", WorldContentFeed::On()},
			{"by", by},
		});
	});
}

uint32 ReleaseCapsMask()
{
	return g_release_caps;
}

void PlayerResult(uint32 server, uint32 serial, bool ok)
{
	auto it = actions.find(serial);
	if (it == actions.end() || it->second.server != server) return;
	auto reply = std::move(it->second.reply);
	actions.erase(it);
	reply(ok ? proto::Status::Ok : proto::Status::Refused, {{"message", ok ? "Applied" : "Player unavailable"}});
}

void Process()
{
	for (auto i = actions.begin(); i != actions.end();) {
		if (NowMs() - i->second.sent < 4000) { ++i; continue; }
		auto reply = std::move(i->second.reply);
		i = actions.erase(i);
		reply(proto::Status::Failed, {{"message", "Zone did not confirm. Outcome unknown."}});
	}
	static uint32 sweep = 0;
	if (NowMs() - sweep > 10000) {
		sweep = NowMs();
		for (auto i = selections.begin(); i != selections.end();) {
			if (sweep - i->second.seen > 60000) i = selections.erase(i);
			else ++i;
		}
	}
	if (!g_management.empty()) {
		const uint32 now = NowMs();
		for (auto it = g_management.begin(); it != g_management.end();) {
			if (now - it->second.sent_ms < kManagementTimeoutMs) {
				++it;
				continue;
			}
			const auto p = it->second;
			it           = g_management.erase(it);
			if (g_control_answers.TimedOut()) {
				LogWarning(
					"hs-control link: hs-control did not answer an ingame.policy request in [{}] s and has answered none on "
					"this connection: it may be older than world (N8c); Server Management answers Unavailable until it "
					"answers or reconnects",
					kManagementTimeoutMs / 1000
				);
			}
			else {
				LogWarning("hs-control link: hs-control did not answer an ingame.policy request in [{}] s", kManagementTimeoutMs / 1000);
			}
			ManagementUnavailable(p.character_id, p.action, p.id, "Server Management is unavailable: hs-control did not answer.");
		}
	}
	if (!g_connection || !g_zones_timer.Check()) {
		return;
	}
	auto zones     = ZonesJson();
	auto signature = proto::Dump(zones);
	if (signature != g_zones_signature) {
		g_zones_signature = std::move(signature);
		Event(json{{"op", proto::op::kZonesChanged}, {"zones", std::move(zones)}});
	}
}

} // namespace WorldControlLink
