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

#include "common/classes.h"
#include "common/emu_versions.h"
#include "common/guilds.h"
#include "common/races.h"
#include "world/wguild_mgr.h"
#include "common/content_audit.h"
#include "common/content_feed.h"
#include "common/hs_audit.h"
#include "common/hs_build_id.h"
#include "common/hs_content_invalidate.h"
#include "common/hs_reload_generation.h"
#include "common/hs_reload_choices.h"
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
#include "common/zone_store.h"
#include "common/rulesys.h"
#include "common/strings.h"
#include <chrono>
#include "world/clientlist.h"
#include "world/cliententry.h"
#include "world/dynamic_zone_manager.h"
#include "world/login_server_list.h"
#include "world/shared_task_manager.h"
#include "world/world_cluster.h"
#include "world/world_config.h"
#include "world/world_content_feed.h"
#include "world/world_leader.h"
#include "world/worlddb.h"
#include "world/zone_host_link.h"
#include "world/zonelist.h"
#include "world/zoneserver.h"

#include "fmt/format.h"

#include <algorithm>
#include <charconv>
#include <cstring>
#include <memory>
#include <map>
#include <openssl/rand.h>
#include <string>
#include <utility>
#include <set>

namespace WorldControlLink {

namespace {

namespace proto = hs::control::protocol;
using nlohmann::json;

bool ReadU32Field(const json& object, const char* name, uint32_t max, uint32_t& out)
{
	const auto it = object.find(name);
	if (it == object.end() || !it->is_number_integer()) return false;
	if (it->is_number_unsigned()) {
		const auto value = it->get<uint64_t>();
		if (value > max) return false;
		out = static_cast<uint32_t>(value);
		return true;
	}
	const auto value = it->get<int64_t>();
	if (value < 0 || static_cast<uint64_t>(value) > max) return false;
	out = static_cast<uint32_t>(value);
	return true;
}

// The 32-bit game timer wraps after about 49 days. Keep a monotonic
// process baseline independent of controller connection and reloads.
const auto g_world_started = std::chrono::steady_clock::now();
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
			{"long_name", z->GetZoneID() ? std::string(z->GetZoneLongName()) : std::string()},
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
		{"online_clients", ClientList::Instance()->GetClientCount()},
		{"world_uptime_s", std::chrono::duration_cast<std::chrono::seconds>(
			std::chrono::steady_clock::now() - g_world_started).count()},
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
	std::string token;
	uint32 created_ms;
};
using SelectionKey = std::pair<std::string, uint32>;
std::map<SelectionKey, Selection> selections;
struct PendingAction {
	uint32 server, sent;
	Replier reply;
};
using ActionKey = std::pair<uint64, uint32>;
std::map<ActionKey, PendingAction> actions;
struct PendingInspect {
	uint32 server, sent;
	Replier reply;
};
std::map<ActionKey, PendingInspect> inspections;
uint32 action_id = 0;
static constexpr size_t kMaxSelections = 4096;

static std::string GenerateToken()
{
	unsigned char buf[16];
	if (RAND_bytes(buf, static_cast<int>(sizeof(buf))) != 1) return {};
	static constexpr char hex_lower[] = "0123456789abcdef";
	std::string token(32, '\0');
	for (int i = 0; i < 16; ++i) {
		token[i * 2] = hex_lower[(buf[i] >> 4) & 0x0F];
		token[i * 2 + 1] = hex_lower[buf[i] & 0x0F];
	}
	return token;
}

static void CleanupSelections(uint32 now_ms)
{
	for (auto it = selections.begin(); it != selections.end();) {
		if (static_cast<uint32>(now_ms - it->second.created_ms) >= 30000u) it = selections.erase(it);
		else ++it;
	}
}

hs::live::Target Current(ClientListEntry* c)
{
	auto* server = c->Server();
	return {c->AccountID(), c->CharID(), c->zone(), c->instance(), server ? server->GetID() : 0,
		c->HailstoneSessionCharacter() == c->CharID() ? c->HailstoneSession() : 0};
}

void Players(const json& body, const Replier& reply)
{
	// --- Strict operator_key validation ---
	auto op_it = body.find("operator_key");
	if (op_it == body.end() || !op_it->is_string()) {
		reply(proto::Status::Refused, {{"message", "Missing or invalid operator_key."}});
		return;
	}
	const auto& operator_key = op_it->get_ref<const std::string&>();
	if (operator_key.empty() || operator_key.size() > 128) {
		reply(proto::Status::Refused, {{"message", "operator_key must be 1 to 128 characters."}});
		return;
	}

	// --- Optional q (string) ---
	std::string query;
	auto q_it = body.find("q");
	if (q_it != body.end()) {
		if (!q_it->is_string()) {
			reply(proto::Status::Refused, {{"message", "Invalid q parameter."}});
			return;
		}
		query = Strings::ToLower(q_it->get_ref<const std::string&>());
	}

	// --- Optional offset (unsigned integer <= UINT32_MAX) ---
	size_t offset = 0;
	auto off_it = body.find("offset");
	if (off_it != body.end()) {
		if (!off_it->is_number_integer()) {
			reply(proto::Status::Refused, {{"message", "Invalid offset parameter."}});
			return;
		}
		uint64_t ov = 0;
		if (off_it->is_number_unsigned()) ov = off_it->get<uint64_t>();
		else {
			const auto signed_value = off_it->get<int64_t>();
			if (signed_value < 0) {
				reply(proto::Status::Refused, {{"message", "Invalid offset parameter."}});
				return;
			}
			ov = static_cast<uint64_t>(signed_value);
		}
		if (ov > UINT32_MAX) {
			reply(proto::Status::Refused, {{"message", "offset exceeds maximum value."}});
			return;
		}
		offset = static_cast<size_t>(ov);
	}

	// --- Optional manage (boolean) ---
	bool manage = false;
	auto mg_it = body.find("manage");
	if (mg_it != body.end()) {
		if (!mg_it->is_boolean()) {
			reply(proto::Status::Refused, {{"message", "Invalid manage parameter."}});
			return;
		}
		manage = mg_it->get<bool>();
	}
	bool inspect = false;
	auto in_it = body.find("inspect");
	if (in_it != body.end()) {
		if (!in_it->is_boolean()) {
			reply(proto::Status::Refused, {{"message", "Invalid inspect parameter."}});
			return;
		}
		inspect = in_it->get<bool>();
	}

	const uint32 now = NowMs();
	CleanupSelections(now);
	if (manage && (!WorldLeader::Leading() || WorldCluster::HandoverBegan() || WorldCluster::HandingOver())) {
		reply(proto::Status::Refused, {{"message", "World is not accepting player actions during handover."}});
		return;
	}

	std::vector<ClientListEntry*> entries;
	ClientList::Instance()->GetClients("", entries);

	entries.erase(std::remove_if(entries.begin(), entries.end(), [&](auto* c) {
		return !c || !c->CharID() ||
			(c->Online() != CLE_Status::InZone && c->Online() != CLE_Status::Zoning) ||
			Strings::ToLower(std::string(c->name())).find(query) == std::string::npos;
	}), entries.end());

	std::sort(entries.begin(), entries.end(),
		[](auto* a, auto* b) { return a->CharID() < b->CharID(); });

	json rows = json::array();
	for (size_t i = offset; i < entries.size() && rows.size() < 50; ++i) {
		auto* c = entries[i];
		auto t = Current(c);
		std::string sel_token;

		if ((manage || inspect) && c->Admin() == 0 && c->Online() == CLE_Status::InZone) {
			SelectionKey key{operator_key, t.character};
			auto sel_it = selections.find(key);

			if (sel_it != selections.end() &&
			    (!sel_it->second.target.Matches(t) ||
			     static_cast<uint32>(now - sel_it->second.created_ms) >= 30000u)) {
				selections.erase(sel_it);
				sel_it = selections.end();
			}
			if (sel_it != selections.end()) {
				// Reuse only if exact target match and age < 30 s; never refresh created_ms.
				sel_token = sel_it->second.token;
			} else if (t.Complete() && selections.size() < kMaxSelections) {
				auto token = GenerateToken();
				if (!token.empty()) {
					selections.emplace(key, Selection{t, token, now});
					sel_token = token;
				}
				// RNG failure or map full: leave sel_token empty (never predictable).
			}
		}

		const auto guild = c->GuildID() == GUILD_NONE ? 0u : c->GuildID();
		const auto version = static_cast<EQ::versions::ClientVersion>(c->GetClientVersion());
		rows.push_back({{"id", t.character}, {"name", hs::audit::CleanText(c->name())}, {"level", c->level()},
			{"class_id", c->class_()}, {"class_name", GetClassIDName(c->class_())},
			{"race", c->race()}, {"race_name", GetRaceIDName(c->race())},
			{"guild_id", guild}, {"guild_name", guild ? hs::audit::CleanText(guild_mgr.GetGuildName(guild)) : ""},
			{"client_version", c->GetClientVersion()}, {"client_name", EQ::versions::ClientVersionName(version)},
			{"zone", t.zone}, {"instance", t.instance},
			{"state", c->Online() == CLE_Status::InZone ? "in zone" : "zoning"},
			{"selection", sel_token}});
	}

	reply(proto::Status::Ok, {{"rows", rows}, {"total", entries.size()}});
}

void RestartWarning(const json& body, const Replier& reply)
{
	// WorldLink adds "op". Only accept a minute count, never arbitrary broadcast text.
	const auto field = body.find("minutes");
	if (!WorldLeader::Leading() || WorldCluster::HandoverBegan() || WorldCluster::HandingOver() ||
	    field == body.end() || !field->is_number_integer() ||
	    *field < 0 || field->get<uint64_t>() > 60) {
		reply(proto::Status::Refused, {{"message", "Expected a restart warning of 0 to 60 whole minutes."}});
		return;
	}
	const auto minutes = field->get<unsigned>();
	const std::string message = minutes
		? fmt::format("Scheduled restart in {} minute{}. You may be disconnected.",
			minutes, minutes == 1 ? "" : "s")
		: "The scheduled restart has been cancelled.";

	auto* zones = ZSList::Instance();
	zones->SendEmoteMessageRaw(nullptr, 0, AccountStatus::Player, Chat::Yellow, message.c_str());
	ServerPacket packet(ServerOP_WWMarquee, sizeof(WWMarquee_Struct));
	auto* marquee = reinterpret_cast<WWMarquee_Struct*>(packet.pBuffer);
	marquee->type       = Chat::Yellow;
	marquee->priority   = 510;
	marquee->duration   = 5000;
	marquee->min_status = AccountStatus::Player;
	marquee->max_status = AccountStatus::Player;
	strn0cpy(marquee->message, message.c_str(), sizeof(marquee->message));
	zones->SendPacketToOwners(&packet);
	reply(proto::Status::Ok, {{"minutes", minutes}});
}

void PlayerAction(const json& body, const Replier& reply)
{
	const auto world_epoch = WorldLeader::WorldEpoch();
	if (!WorldLeader::Leading() || !world_epoch || WorldCluster::HandoverBegan() || WorldCluster::HandingOver()) {
		reply(proto::Status::Refused, {{"message", "This world is not accepting player actions."}});
		return;
	}

	// --- Strict operator_key validation (1..128 string) ---
	auto op_it = body.find("operator_key");
	if (op_it == body.end() || !op_it->is_string()) {
		reply(proto::Status::Refused, {{"message", "Missing or invalid operator_key."}});
		return;
	}
	const auto& operator_key = op_it->get_ref<const std::string&>();
	if (operator_key.empty() || operator_key.size() > 128) {
		reply(proto::Status::Refused, {{"message", "operator_key must be 1 to 128 characters."}});
		return;
	}

	// --- id: integer in uint32 range ---
	auto id_it = body.find("id");
	if (id_it == body.end() || !id_it->is_number_integer()) {
		reply(proto::Status::Refused, {{"message", "Missing or invalid player id."}});
		return;
	}
	uint64_t id_val = 0;
	if (id_it->is_number_unsigned()) id_val = id_it->get<uint64_t>();
	else {
		const auto signed_value = id_it->get<int64_t>();
		if (signed_value < 0) {
			reply(proto::Status::Refused, {{"message", "Missing or invalid player id."}});
			return;
		}
		id_val = static_cast<uint64_t>(signed_value);
	}
	if (id_val > UINT32_MAX) {
		reply(proto::Status::Refused, {{"message", "Player id exceeds maximum value."}});
		return;
	}
	const auto player_id = static_cast<uint32_t>(id_val);

	// --- selection: exactly 32 lowercase hex characters ---
	auto sel_it = body.find("selection");
	if (sel_it == body.end() || !sel_it->is_string()) {
		reply(proto::Status::Refused, {{"message", "Missing or invalid selection token."}});
		return;
	}
	const auto& sel_token = sel_it->get_ref<const std::string&>();
	if (sel_token.size() != 32) {
		reply(proto::Status::Refused, {{"message", "Invalid selection token format."}});
		return;
	}
	for (char ch : sel_token) {
		if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) {
			reply(proto::Status::Refused, {{"message", "Invalid selection token format."}});
			return;
		}
	}

	// --- action: live player operations, including same-zone teleport/summon ---
	auto act_it = body.find("action");
	if (act_it == body.end() || !act_it->is_string()) {
		reply(proto::Status::Refused, {{"message", "Missing or invalid action."}});
		return;
	}
	const auto& action = act_it->get_ref<const std::string&>();
	if (action != "kick" && action != "message" && action != "heal" && action != "kill" && action != "ban" && action != "teleport" && action != "summon" && action != "move_item" && action != "remove_item" && action != "set_coin" && action != "set_item" && action != "update_item") {
		reply(proto::Status::Refused, {{"message", "Action is unsupported."}});
		return;
	}
	json position = json::object();
	json inventory_move = json::object();
	json inventory_remove = json::object();
	json inventory_coin = json::object();
	json inventory_item = json::object();
	if (action == "move_item") {
		uint32_t from_slot = 0, to_slot = 0, expected_from = 0, expected_to = 0;
		if (!ReadU32Field(body, "from_slot", 32767, from_slot) ||
		    !ReadU32Field(body, "to_slot", 32767, to_slot) ||
		    !ReadU32Field(body, "expected_from_item_id", UINT32_MAX, expected_from) ||
		    !ReadU32Field(body, "expected_to_item_id", UINT32_MAX, expected_to) ||
		    !hs::live::ValidPlayerInventoryMoveRequest(from_slot, to_slot, expected_from, expected_to)) {
			reply(proto::Status::Refused, {{"message", "Inventory move request is invalid."}});
			return;
		}
		inventory_move = {{"from_slot", from_slot}, {"to_slot", to_slot},
			{"expected_from_item_id", expected_from}, {"expected_to_item_id", expected_to}};
	}
	else if (action == "remove_item") {
		auto edit_it = body.find("inventory_remove");
		if (edit_it == body.end() || !edit_it->is_object() || edit_it->size() != 3 ||
		    !edit_it->contains("force_empty") || !edit_it->at("force_empty").is_boolean()) {
			reply(proto::Status::Refused, {{"message", "Inventory removal request is invalid."}});
			return;
		}
		uint32_t slot = 0, expected_item = 0;
		if (!ReadU32Field(*edit_it, "slot", UINT32_MAX, slot) || !ReadU32Field(*edit_it, "expected_item_id", UINT32_MAX, expected_item) ||
		    !hs::live::ValidPlayerInventoryRemove(slot, expected_item)) {
			reply(proto::Status::Refused, {{"message", "Inventory removal request is invalid."}});
			return;
		}
		inventory_remove = {{"slot", slot}, {"expected_item_id", expected_item}, {"force_empty", edit_it->at("force_empty")}};
	}
	else if (action == "set_item" || action == "update_item") {
		auto edit_it = body.find("inventory_item");
		uint32_t slot = 0, expected_item = 0, item_id = 0, color = 0;
		if (edit_it == body.end() || !edit_it->is_object() ||
			!ReadU32Field(*edit_it, "slot", INT16_MAX, slot) ||
			!ReadU32Field(*edit_it, "expected_item_id", UINT32_MAX, expected_item) ||
			(action == "set_item" && !ReadU32Field(*edit_it, "item_id", UINT32_MAX, item_id))) {
			reply(proto::Status::Refused, {{"message", "Inventory item request is invalid."}});
			return;
		}
		bool charges_present = false;
		int32_t charges = 0;
		if (edit_it->contains("charges")) {
			const auto& value = edit_it->at("charges");
			if (!value.is_number_integer() || value.get<int64_t>() < INT32_MIN || value.get<int64_t>() > INT32_MAX) {
				reply(proto::Status::Refused, {{"message", "Inventory item request is invalid."}});
				return;
			}
			charges = static_cast<int32_t>(value.get<int64_t>());
			charges_present = true;
		}
		if ((edit_it->contains("attuned") && !edit_it->at("attuned").is_boolean()) ||
			(edit_it->contains("color") && !ReadU32Field(*edit_it, "color", UINT32_MAX, color))) {
			reply(proto::Status::Refused, {{"message", "Inventory item request is invalid."}});
			return;
		}
		uint32_t augment_count = 0;
		if (edit_it->contains("augments")) {
			const auto& augments = edit_it->at("augments");
			if (!augments.is_array() || augments.size() > hs::live::kPlayerInventoryAugmentSlots) {
				reply(proto::Status::Refused, {{"message", "Inventory item request is invalid."}});
				return;
			}
			augment_count = static_cast<uint32_t>(augments.size());
			for (const auto& augment : augments) {
				if (!augment.is_number_integer() || augment.get<int64_t>() < 0 || augment.get<uint64_t>() > UINT32_MAX) {
					reply(proto::Status::Refused, {{"message", "Inventory item request is invalid."}});
					return;
				}
			}
		}
		const bool valid = action == "set_item"
			? hs::live::ValidPlayerInventorySet(slot, item_id, charges_present, charges, augment_count)
			: hs::live::ValidPlayerInventoryUpdate(slot, expected_item, charges_present, charges, augment_count);
		if (!valid) {
			reply(proto::Status::Refused, {{"message", "Inventory item request is invalid."}});
			return;
		}
		inventory_item = *edit_it;
	}
	else if (action == "set_coin") {
		auto edit_it = body.find("inventory_coin");
		uint32_t platinum = 0, gold = 0, silver = 0, copper = 0;
		if (edit_it == body.end() || !edit_it->is_object() || edit_it->size() != 4 ||
			!ReadU32Field(*edit_it, "platinum", hs::live::kPlayerCoinDenominationMax, platinum) ||
			!ReadU32Field(*edit_it, "gold", hs::live::kPlayerCoinDenominationMax, gold) ||
			!ReadU32Field(*edit_it, "silver", hs::live::kPlayerCoinDenominationMax, silver) ||
			!ReadU32Field(*edit_it, "copper", hs::live::kPlayerCoinDenominationMax, copper) ||
			!hs::live::ValidPlayerCoin(platinum, gold, silver, copper)) {
			reply(proto::Status::Refused, {{"message", "Player coin request is invalid."}});
			return;
		}
		inventory_coin = {{"platinum", platinum}, {"gold", gold}, {"silver", silver}, {"copper", copper}};
	}
	if (action == "teleport" || action == "summon") {
		auto pos_it = body.find("position");
		if (pos_it == body.end() || !pos_it->is_object() || pos_it->size() != 3) {
			reply(proto::Status::Refused, {{"message", "Player movement requires bounded coordinates."}});
			return;
		}
		for (const auto* field : {"x", "y", "z"}) {
			auto value = pos_it->find(field);
			if (value == pos_it->end() || !value->is_number()) {
				reply(proto::Status::Refused, {{"message", "Player movement requires bounded coordinates."}});
				return;
			}
			double number = value->get<double>();
			if (!hs::live::FinitePositionComponent(number)) {
				reply(proto::Status::Refused, {{"message", "Player movement coordinates are out of range."}});
				return;
			}
			position[field] = number;
		}
	}

	// --- message: required for "message", optional for "kick"; always safe empty for kick ---
	std::string message;
	if (action == "message") {
		auto msg_it = body.find("message");
		if (msg_it == body.end() || !msg_it->is_string()) {
			reply(proto::Status::Refused, {{"message", "Message action requires a string message."}});
			return;
		}
		message = msg_it->get_ref<const std::string&>();
		std::string reason;
		if (!hs::live::ValidPlayerMessage(message, reason)) {
			reply(proto::Status::Refused, {{"message", reason}});
			return;
		}
	}
	if (action == "ban") {
		auto reason_it = body.find("message");
		if (reason_it == body.end() || !reason_it->is_string() ||
			!hs::live::ValidPlayerBanReason(reason_it->get_ref<const std::string&>())) {
			reply(proto::Status::Refused, {{"message", "Ban requires a valid reason."}});
			return;
		}
		message = reason_it->get_ref<const std::string&>();
	}
	// kick: message stays empty (safe default for cluster payload)

	// --- Live client validation ---
	auto* c = ClientList::Instance()->FindCLEByCharacterID(player_id);
	if (!c || c->Online() != CLE_Status::InZone) {
		reply(proto::Status::Refused, {{"message", "Player is not in zone."}});
		return;
	}
	if (c->Admin() != 0) {
		reply(proto::Status::Refused, {{"message", "Cannot target an admin player."}});
		return;
	}

	const auto t = Current(c);
	if (!t.Complete() || !c->Server()) {
		reply(proto::Status::Refused, {{"message", "Player session is not available."}});
		return;
	}

	// --- Selector lookup and validation ---
	SelectionKey key{operator_key, player_id};
	auto sel_entry = selections.find(key);
	if (sel_entry == selections.end()) {
		reply(proto::Status::Refused, {{"message", "No valid selection for this player."}});
		return;
	}

	const auto& stored = sel_entry->second;

	if (stored.token != sel_token) {
		reply(proto::Status::Refused, {{"message", "Selection token mismatch."}});
		return;
	}

	const uint32 now = NowMs();
	if (static_cast<uint32>(now - stored.created_ms) >= 30000u) {
		selections.erase(sel_entry);
		reply(proto::Status::Refused, {{"message", "Selection has expired. Refresh the roster."}});
		return;
	}

	if (!stored.target.Matches(t)) {
		selections.erase(sel_entry);
		reply(proto::Status::Refused, {{"message", "Player changed sessions or zones. Refresh the roster."}});
		return;
	}
	if (!WorldCluster::ZoneTakes(t.server, hs::cluster::op::kPlayerActionEpoch)) {
		reply(proto::Status::Refused, {{"message", "The owning zone has not advertised safe player-action support."}});
		return;
	}

	if (actions.size() >= kMaxSelections) {
		reply(proto::Status::Refused, {{"message", "Player action queue is full. Try again shortly."}});
		return;
	}
	uint32 rid = 0;
	for (size_t attempt = 0; attempt <= actions.size(); ++attempt) {
		++action_id;
		if (action_id && !actions.contains({world_epoch, action_id})) { rid = action_id; break; }
	}
	if (!rid) {
		reply(proto::Status::Failed, {{"message", "Could not allocate a player action request."}});
		return;
	}

	// --- Reserve the request before consuming its selector. ---
	const ActionKey pending_key{world_epoch, rid};
	if (!actions.emplace(pending_key, PendingAction{t.server, now, reply}).second) {
		reply(proto::Status::Failed, {{"message", "Could not reserve a player action request."}});
		return;
	}
	selections.erase(sel_entry);

	// The zone compares this absolute deadline against its system clock, so an action held by a freeze,
	// reconnect or ownership move expires instead of executing after the dashboard has timed out.
	const auto deadline_ms = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
		(std::chrono::system_clock::now() + std::chrono::milliseconds(hs::live::kPlayerActionDeadlineMs)).time_since_epoch()).count());
	// --- Dispatch cluster command ---
	WorldCluster::SendBody(c->Server(), {{"op", "player.action"}, {"serial", rid},
		{"deadline_ms", deadline_ms}, {"world_epoch", world_epoch},
		{"id", player_id}, {"account_id", t.account_id},
		{"zone", t.zone}, {"instance", t.instance},
		{"server", t.server}, {"session", t.session},
		{"action", action}, {"message", message}, {"position", position},
		{"inventory_move", inventory_move}, {"inventory_remove", inventory_remove}, {"inventory_coin", inventory_coin},
		{"inventory_item", inventory_item}});
}

void PlayerInspect(const json& body, const Replier& reply)
{
	const auto world_epoch = WorldLeader::WorldEpoch();
	if (!WorldLeader::Leading() || !world_epoch || WorldCluster::HandoverBegan() || WorldCluster::HandingOver()) {
		reply(proto::Status::Refused, {{"message", "This world is not accepting player inspection."}});
		return;
	}
	auto op_it = body.find("operator_key"), id_it = body.find("id"), sel_it = body.find("selection");
	if (op_it == body.end() || !op_it->is_string() || op_it->get_ref<const std::string&>().empty() ||
	    op_it->get_ref<const std::string&>().size() > 128 || id_it == body.end() || !id_it->is_number_integer() ||
	    sel_it == body.end() || !sel_it->is_string()) {
		reply(proto::Status::Refused, {{"message", "Invalid player inspection request."}});
		return;
	}
	uint64_t id = 0;
	if (id_it->is_number_unsigned()) id = id_it->get<uint64>();
	else { const auto n = id_it->get<int64>(); if (n < 0) id = UINT64_MAX; else id = static_cast<uint64>(n); }
	if (!id || id > UINT32_MAX) {
		reply(proto::Status::Refused, {{"message", "Invalid player inspection target."}});
		return;
	}
	const auto& token = sel_it->get_ref<const std::string&>();
	if (token.size() != 32 || token.find_first_not_of("0123456789abcdef") != std::string::npos) {
		reply(proto::Status::Refused, {{"message", "Invalid player selection."}});
		return;
	}
	const uint32 player_id = static_cast<uint32>(id);
	auto* c = ClientList::Instance()->FindCLEByCharacterID(player_id);
	if (!c || c->Online() != CLE_Status::InZone || c->Admin() != 0 || !c->Server()) {
		reply(proto::Status::Refused, {{"message", "Player is not available for inspection."}});
		return;
	}
	const auto target = Current(c);
	SelectionKey key{op_it->get<std::string>(), player_id};
	auto selection = selections.find(key);
	const uint32 now = NowMs();
	if (!target.Complete() || selection == selections.end() || selection->second.token != token ||
	    static_cast<uint32>(now - selection->second.created_ms) >= 30000u || !selection->second.target.Matches(target)) {
		if (selection != selections.end()) selections.erase(selection);
		reply(proto::Status::Refused, {{"message", "Player selection expired or changed. Refresh the roster."}});
		return;
	}
	if (!WorldCluster::ZoneTakes(target.server, hs::cluster::op::kPlayerInspect)) {
		reply(proto::Status::Refused, {{"message", "The owning zone has not advertised safe player-inspection support."}});
		return;
	}
	if (inspections.size() >= kMaxSelections) {
		reply(proto::Status::Refused, {{"message", "Player inspection queue is full."}});
		return;
	}
	uint32 serial = 0;
	for (size_t attempt = 0; attempt <= inspections.size(); ++attempt) {
		++action_id;
		if (action_id && !inspections.contains({world_epoch, action_id}) && !actions.contains({world_epoch, action_id})) {
			serial = action_id;
			break;
		}
	}
	if (!serial) return reply(proto::Status::Failed, {{"message", "Could not allocate an inspection request."}});
	const ActionKey pending{world_epoch, serial};
	if (!inspections.emplace(pending, PendingInspect{target.server, now, reply}).second)
		return reply(proto::Status::Failed, {{"message", "Could not reserve an inspection request."}});
	selections.erase(selection);
	const auto deadline_ms = static_cast<uint64>(std::chrono::duration_cast<std::chrono::milliseconds>(
		(std::chrono::system_clock::now() + std::chrono::milliseconds(hs::live::kPlayerActionDeadlineMs)).time_since_epoch()).count());
	WorldCluster::SendBody(c->Server(), {{"op", "player.inspect"}, {"serial", serial}, {"deadline_ms", deadline_ms},
		{"world_epoch", world_epoch}, {"id", player_id}, {"account_id", target.account_id}, {"zone", target.zone},
		{"instance", target.instance}, {"server", target.server}, {"session", target.session}});
}

void Rules(const Replier& reply)
{
	auto* manager = RuleManager::Instance();
	std::vector<std::string> names;
	manager->ListRules("", names);
	json values = json::object();
	// Never return free-form strings (paths, keys or third-party configuration).
	const int numeric_count = RuleManager::IntRuleCount + RuleManager::RealRuleCount + RuleManager::BoolRuleCount;
	const int count = numeric_count + RuleManager::StringRuleCount;
	json string_names = json::array();
	for (int i = 0; i < count && i < static_cast<int>(names.size()); ++i) {
		if (i >= numeric_count) {
			string_names.push_back(names[i]);
			continue;
		}
		std::string value;
		if (manager->GetRule(names[i], value)) values[names[i]] = value;
	}
	reply(proto::Status::Ok, {{"id", manager->GetActiveRulesetID()}, {"name", manager->GetActiveRuleset()},
		{"values", values}, {"string_names", string_names}});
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
	else if (op == proto::op::kZoneStart) {
		hs::control::protocol::ZoneStartRequest request;
		std::string error;
		if (!hs::control::protocol::ParseZoneStartRequest(body, request, error)) {
			LogError("hs-control zone.start refused: invalid request ({})", error);
			reply(proto::Status::Refused, json{{"status", "invalid_request"}, {"message", error}});
			return;
		}
		if (!WorldLeader::Leading() || WorldCluster::HandoverBegan() || WorldCluster::HandingOver()) {
			LogError("hs-control zone.start refused: World is not leading or handover is active");
			reply(proto::Status::Refused, json{{"status", "disabled"}, {"leading", WorldLeader::Leading()},
				{"handover_began", WorldCluster::HandoverBegan()}, {"handing_over", WorldCluster::HandingOver()},
				{"message", "World is not leading or a handover is active."}});
			return;
		}
		const auto& name = request.zone;
		const std::string admin = request.actor.name.empty() ? "*hs-control" : request.actor.name;
		const uint32 zone_id = ZoneID(name);
		if (!zone_id || name != ZoneName(zone_id) || !GetZone(zone_id, 0)) {
			LogError("hs-control zone.start refused: base zone [{}] is unavailable (id [{}])", name, zone_id);
			reply(proto::Status::Refused, json{{"status", "invalid_zone"}, {"zone_id", zone_id}, {"zone", name},
				{"message", "The requested base zone is unavailable."}});
			return;
		}
		if (auto* running = ZSList::Instance()->FindByZoneID(zone_id); running && running->GetInstanceID() == 0) {
			reply(proto::Status::Ok, json{{"status", running->IsBootingUp() ? "starting" : "running"}});
			return;
		}
		const auto boot = WorldZoneHosts::Boot(zone_id, 0, hs::hosts::StartReason::GmBoot, false, admin);
		if (!boot) {
			LogError("hs-control zone.start refused: no eligible zone host for [{}]", name);
			reply(proto::Status::Refused, json{{"status", "unavailable"}, {"message", "No eligible zone host is available."}});
			return;
		}
		reply(proto::Status::Ok, json{{"status", "starting"}, {"boot", boot}});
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
	else if (op == "players.online") {
		// Is this character in a zone or between zones. A handover or a standby world does not know yet.
		if (body.size() != 2 || !body.contains("id") || !body.at("id").is_number_unsigned() || // op and id
		    !WorldLeader::Leading() || WorldCluster::HandoverBegan() || WorldCluster::HandingOver()) {
			reply(proto::Status::Refused, {{"message", "World cannot say who is online."}});
			return;
		}
		const auto ids = ClientList::Instance()->InZoneCharacterIds();
		reply(proto::Status::Ok, {{"online", std::find(ids.begin(), ids.end(), body.at("id").get<uint64>()) != ids.end()}});
	}
	else if (op == "petitions.refresh") {
		if (body.size() != 1 || !WorldLeader::Leading() || WorldCluster::HandoverBegan() || WorldCluster::HandingOver()) {
			reply(proto::Status::Refused, {{"message", "World cannot refresh petitions right now."}});
			return;
		}
		ServerPacket pack(ServerOP_Petition, sizeof(ServerPetitionUpdate_Struct));
		memset(pack.pBuffer, 0, pack.size);
		auto* update = reinterpret_cast<ServerPetitionUpdate_Struct*>(pack.pBuffer);
		update->petid = 0;
		update->status = 1;
		ZSList::Instance()->SendPacket(&pack);
		reply(proto::Status::Ok, {{"refreshed", true}});
	}
	else if (op == "players.action") {
		PlayerAction(body, reply);
	}
	else if (op == "players.inspect") {
		PlayerInspect(body, reply);
	}
	else if (op == "restart.warning") {
		RestartWarning(body, reply);
	}
	else if (op == "world.lock.read" || op == "world.lock.set") {
		// Check and apply on the world loop, serialized with console and in-game changes.
		const bool write = op == "world.lock.set";
		if (!WorldLeader::Leading() || WorldCluster::HandoverBegan() || WorldCluster::HandingOver() ||
		    body.size() != (write ? 3u : 1u) ||
		    (write && (!body.contains("before") || !body.at("before").is_boolean() ||
		               !body.contains("locked") || !body.at("locked").is_boolean() ||
		               body.at("before") == body.at("locked") || body.at("before") != WorldConfig::get()->Locked))) {
			reply(proto::Status::Refused, {{"message", "Invalid or stale lock request or world handover active"}});
			return;
		}
		if (write) {
			if (body.at("locked").get<bool>()) WorldConfig::LockWorld();
			else WorldConfig::UnlockWorld();
			if (LoginServerList::Instance()->Connected()) LoginServerList::Instance()->SendStatus();
		}
		reply(proto::Status::Ok, {{"locked", WorldConfig::get()->Locked}});
	}
	else if (op == "motd.read" || op == "motd.refresh") {
		if (op == "motd.refresh") database.LoadVariables();
		std::string variable;
		database.GetVariable("MOTD", variable);
		const std::string rule = RuleS(World, MOTD);
		reply(proto::Status::Ok, {{"rule", rule}, {"variable", variable}, {"effective", rule.empty() ? variable : rule}});
	}
	else if (op == "server.reload") {
		if (body.size() != 2 || !body.contains("id") || !body.at("id").is_number_unsigned() ||
		    body.at("id") >= static_cast<int>(ServerReload::Max) ||
		    !hs::control::OfferedReload(body.at("id").get<int>())) {
			reply(proto::Status::Refused, {{"message", "Unsupported reload type"}});
			return;
		}
		const auto type = static_cast<ServerReload::Type>(body.at("id").get<int>());
		if (type == ServerReload::Variables) database.LoadVariables();
		bool receipt_tracked = false;
		const auto generation = ZSList::Instance()->SendServerReload(type, nullptr, &receipt_tracked);
		reply(proto::Status::Ok, {{"dispatched", true}, {"generation", generation}, {"tracked", receipt_tracked}});
	}
	else if (op == "server.reload.status") {
		if (body.size() != 2 || !body.contains("generation") || !body.at("generation").is_number_unsigned() ||
		    body.at("generation").get<uint64>() == 0) {
			reply(proto::Status::Refused, {{"message", "Invalid reload generation"}});
			return;
		}
		reply(proto::Status::Ok, WorldCluster::ReloadStatusJson(body.at("generation").get<uint64>()));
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

void PlayerResult(uint32 server, uint64 epoch, uint32 serial, bool ok, bool outcome_unknown, const std::string& message)
{
	auto it = actions.find({epoch, serial});
	if (it == actions.end() || it->second.server != server) return;
	auto reply = std::move(it->second.reply);
	actions.erase(it);
	const auto response = ok ? std::string("Applied") :
		(hs::live::ValidPlayerResultMessage(message) ? message : std::string("Player unavailable"));
	reply(ok ? proto::Status::Ok : outcome_unknown ? proto::Status::Failed : proto::Status::Refused,
		{{"message", response}, {"outcome_unknown", outcome_unknown}});
}

void PlayerInspectResult(uint32 server, uint64 epoch, uint32 serial, const json& result)
{
	auto it = inspections.find({epoch, serial});
	if (it == inspections.end() || it->second.server != server) return;
	auto reply = std::move(it->second.reply);
	inspections.erase(it);
	auto u32 = [](const json& v) {
		if (!v.is_number_integer()) return false;
		if (v.is_number_unsigned()) return v.get<uint64>() <= UINT32_MAX;
		return v.get<int64>() >= 0 && static_cast<uint64>(v.get<int64>()) <= UINT32_MAX;
	};
	auto i32 = [](const json& v) { return v.is_number_integer() &&
		(v.is_number_unsigned() ? v.get<uint64>() <= INT32_MAX : v.get<int64>() >= -1 && v.get<int64>() <= INT32_MAX); };
	auto i16 = [](const json& v) { return v.is_number_integer() &&
		(v.is_number_unsigned() ? v.get<uint64>() <= INT16_MAX : v.get<int64>() >= INT16_MIN && v.get<int64>() <= INT16_MAX); };
	bool valid_mask = false;
	if (result.is_object()) {
		const auto mask = result.find("possessions_mask");
		valid_mask = mask != result.end() && mask->is_string() &&
			hs::live::ValidPlayerPossessionsMask(mask->get_ref<const std::string&>());
	}
	if (result.is_object() && result.size() == 7 &&
	    result.dump().size() <= hs::live::kPlayerInspectMaxBytes && result.contains("status") && result["status"].is_string()) {
		const auto status = hs::live::ParsePlayerInspectStatus(result["status"].get_ref<const std::string&>());
		if (status == hs::live::PlayerInspectStatus::Stale || status == hs::live::PlayerInspectStatus::Busy ||
		    status == hs::live::PlayerInspectStatus::TooLarge) {
			bool valid_failure = result.contains("kind") && result["kind"].is_number_integer() && result["kind"] == 1 &&
				result.contains("truncated") && result["truncated"].is_boolean() &&
				result.contains("cursor_locked") && result["cursor_locked"].is_boolean() && valid_mask &&
				result.contains("coin") && result["coin"].is_object() && result["coin"].size() == 4 &&
				result.contains("items") && result["items"].is_array();
			if (valid_failure) {
				for (const auto* field : {"platinum", "gold", "silver", "copper"})
					valid_failure = valid_failure && result["coin"].contains(field) && u32(result["coin"][field]);
			}
			if (!valid_failure) {
				reply(proto::Status::Failed, {{"message", "Zone returned an invalid or oversized player inspection."}});
				return;
			}
			const auto reason = status == hs::live::PlayerInspectStatus::Stale ? "stale" :
				status == hs::live::PlayerInspectStatus::Busy ? "busy" : "too_large";
			const auto message = status == hs::live::PlayerInspectStatus::Stale ? "The selected player is no longer available." :
				status == hs::live::PlayerInspectStatus::Busy ? "The selected player is busy. Try again shortly." :
				"The player inspection exceeds the safe response limit.";
			reply(proto::Status::Refused, {{"reason", reason}, {"message", message}});
			return;
		}
	}
	bool valid = result.is_object() && result.size() == 7 && result.dump().size() <= hs::live::kPlayerInspectMaxBytes &&
		result.contains("status") && result["status"].is_string() &&
		hs::live::ParsePlayerInspectStatus(result["status"].get_ref<const std::string&>()) == hs::live::PlayerInspectStatus::Ok &&
		result.contains("kind") && result["kind"].is_number_integer() && result["kind"] == 1 &&
		result.contains("truncated") && result["truncated"].is_boolean() &&
		result.contains("cursor_locked") && result["cursor_locked"].is_boolean() && valid_mask &&
		result.contains("coin") && result["coin"].is_object() && result["coin"].size() == 4 &&
		result.contains("items") && result["items"].is_array() && result["items"].size() <= hs::live::kPlayerInspectMaxItems;
	if (valid) {
		const auto& coin = result["coin"];
		for (const auto* field : {"platinum", "gold", "silver", "copper"}) valid = valid && coin.contains(field) && u32(coin[field]);
		for (size_t i = 0; valid && i < result["items"].size(); ++i) {
			const auto& item = result["items"][i];
			valid = item.is_object() && item.size() == 12 && item.contains("index") && item["index"].is_number_integer() &&
				item["index"] == i && item.contains("slot") && i32(item["slot"]) && item.contains("bag_slot") && i32(item["bag_slot"]) &&
				(item["bag_slot"] == -1 || (item["bag_slot"].is_number_integer() && item["bag_slot"].get<int>() >= 0 && item["bag_slot"].get<int>() < 10)) &&
				item.contains("parent_index") && i32(item["parent_index"]) &&
				(item["parent_index"] == -1 || (item["parent_index"].is_number_integer() && item["parent_index"].get<int>() >= 0 && item["parent_index"].get<int>() < static_cast<int>(i))) &&
				((item["bag_slot"] == -1) == (item["parent_index"] == -1)) &&
				item.contains("item_id") && u32(item["item_id"]) && item["item_id"] != 0 && item.contains("name") &&
				item["name"].is_string() && item["name"].get_ref<const std::string&>().size() <= 128 && item.contains("icon") &&
				u32(item["icon"]) && item.contains("charges") && i16(item["charges"]) &&
				item.contains("attuned") && item["attuned"].is_boolean() && item.contains("tint") && u32(item["tint"]) &&
				item.contains("bag_slots") && u32(item["bag_slots"]) && item["bag_slots"].get<uint64>() <= 10 &&
				item.contains("augments") && item["augments"].is_array() && item["augments"].size() == 6;
			if (valid && item["parent_index"] != -1) {
				const auto& parent = result["items"][static_cast<size_t>(item["parent_index"].get<int>())];
				valid = parent["slot"] == item["slot"] && parent["bag_slots"].get<uint64>() > item["bag_slot"].get<uint64>();
			}
			if (valid) for (const auto& aug : item["augments"]) valid = valid && u32(aug);
		}
	}
	if (!valid) {
		return reply(proto::Status::Failed, {{"message", "Zone returned an invalid or oversized player inspection."}});
	}
	reply(proto::Status::Ok, result);
}

void Process()
{
	for (auto i = actions.begin(); i != actions.end();) {
		if (NowMs() - i->second.sent < hs::live::kPlayerActionPendingMs) { ++i; continue; }
		auto reply = std::move(i->second.reply);
		i = actions.erase(i);
		reply(proto::Status::Failed, {{"message", "Zone did not confirm. Outcome unknown."}});
	}
	for (auto i = inspections.begin(); i != inspections.end();) {
		if (NowMs() - i->second.sent < hs::live::kPlayerActionPendingMs) { ++i; continue; }
		auto reply = std::move(i->second.reply);
		i = inspections.erase(i);
		reply(proto::Status::Failed, {{"message", "Zone did not answer inspection before timeout."}});
	}
	static uint32 sweep = 0;
	if (NowMs() - sweep > 10000) {
		sweep = NowMs();
		CleanupSelections(sweep);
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
