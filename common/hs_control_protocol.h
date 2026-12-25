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
#pragma once

// The link between hs-control and world (docs/server/management.md, "Talking to world", slice M3). hs-control is
// a servertalk client of world with the identity "HsControl"; three ServerOPs (common/servertalk.h) carry one
// envelope each, little-endian:
//
//   0  u32 magic       0x43534854 ("THSC")
//   4  u16 format      1
//   6  u16 status      replies: 0 ok, 1 refused, 2 failed, 3 unknown op; 0 otherwise
//   8  u32 request_id  set by hs-control, echoed in the reply; 0 in events
//   12 u32 json_len    at most 1 MiB
//   16 json_len bytes  one JSON object, UTF-8: {"op": "...", ...}
//
// A packet whose size is not 16 + json_len, whose magic or format is wrong, or whose JSON is not an object with a
// string "op" is dropped and logged by the receiver. JSON rather than a struct per message: the hs-control and world
// builds may differ (step 5's rolling patches), and fields are added without breaking either.
//
// Also here: the pure parts both sides share and the unit tests drive (tests/hs_control_protocol_test.h): the
// request table with its timeouts (hs-control), and the checks of the request fields (world).

#include "common/json/json.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace hs::control::protocol {

constexpr uint32_t kMagic      = 0x43534854; // "THSC" little-endian
constexpr uint16_t kFormat     = 1;
constexpr size_t   kHeaderSize = 16;
constexpr size_t   kMaxJson    = 1024 * 1024;

// The servertalk identity hs-control connects with.
constexpr const char* kIdentity = "HsControl";

enum class Status : uint16_t {
	Ok        = 0,
	Refused   = 1, // world would not do it now (another apply running, content being published, bad fields)
	Failed    = 2, // it ran and failed
	UnknownOp = 3,
};
const char* StatusName(Status s); // "ok", "refused", "failed", "unknown op"

// The ops of step 4 (management.md, "Operations (step 4)").
namespace op {
constexpr const char* kHello          = "hello";          // event, world -> hs-control, on connect
constexpr const char* kFeedVersion    = "feed.version";   // event: the feed moved
constexpr const char* kZonesChanged   = "zones.changed";  // event: zone servers came, went or booted a zone
constexpr const char* kContentStatus  = "content.status"; // request
constexpr const char* kContentApply   = "content.apply";  // request
constexpr const char* kQuestsReload   = "quests.reload";  // request
constexpr const char* kZonesList      = "zones.list";     // request
constexpr const char* kZoneStart       = "zone.start";     // confirmed offline base-zone start through World placement
constexpr const char* kContentPublished = "content.published"; // request (M4a): adopt a publish, invalidate zones
// request, world -> hs-control (N8c): a character's in-game Server Management open or save, answered by hs-control
// with {"reply": hs::management::ReplyJson}. Fields: "request" (hs::management::RequestJson), "account_id",
// "account", "character_id", "character", "status", "zone".
constexpr const char* kDeployRequest = "deploy.request";
constexpr const char* kIngamePolicy = "ingame.policy";
// Step 5, slice D5-6a (hot-patch-ops.md 4.1 rules 3 and 5, 13.1). Requests, hs-control -> world:
// release.caps {"caps": <u32 mask>, "releases": [...]}: world offers new logins only the bits in the mask (the
//   intersection of the running releases' hailstone.caps); answered {"caps", "offered"} (the bits world offers now).
// caps.held {}: answered {"bits": {"<bit>": <live sessions holding it>}, "sessions": n, "unknown": u}, counted over the
//   client list; "unknown" counts the live sessions whose caps world does not know (entries rebuilt from the zones'
//   client reports after a world restart or handover, until the client's next world connection).
constexpr const char* kReleaseCaps = "release.caps";
constexpr const char* kCapsHeld    = "caps.held";
// Step 5, slice C5-8 (client-resume.md 18): resume.metrics {} (hs-control -> world), answered {"at": <unix>, "zones":
// [{"zone_server_id", "received", ...a zone's report}]}: each connected zone server's last resume metrics report, as
// it sent it on HsCluster (the same op name, zone -> world; common/hailstone/resume_metrics.h).
constexpr const char* kResumeMetrics = "resume.metrics";
} // namespace op

struct Envelope {
	uint16_t    status     = 0;
	uint32_t    request_id = 0;
	std::string json;
};

// The packet's bytes. False (and nothing written) when the JSON is over kMaxJson.
bool Encode(const Envelope& envelope, std::string& out, std::string* error = nullptr);

// Checks the header and the size, and that the JSON is one object with a string "op" (which `op` gets). False with
// `error` set otherwise; the caller drops the packet and logs it.
bool Decode(const void* data, size_t size, Envelope& out, nlohmann::json& body, std::string& op, std::string& error);

// A body as JSON text, never throwing on bytes that are not UTF-8 (they become U+FFFD).
std::string Dump(const nlohmann::json& j);

// --- Field checks (world) ---

// A zone short name as zone.short_name holds it: 1-32 of [a-z0-9_].
bool ValidShortName(std::string_view name);

// quests.reload: {"zones": "*" | ["qeynos2", ...], "reset_timers": bool}. `all` true for "*"; otherwise at most 512
// distinct short names, in order of first appearance.
struct QuestReload {
	bool                     all          = false;
	std::vector<std::string> zones;
	bool                     reset_timers = false;
};
bool ParseQuestReload(const nlohmann::json& body, QuestReload& out, std::string& error);

// Who asked, as hs-control sends it with every request that changes something: {"admin": NAME, "admin_id": N,
// "role": ROLE, "source": "web"|"cli", "request_id": "16 hex"}. The audit row world writes names them.
struct Actor {
	std::string             source;
	std::optional<uint32_t> admin_id;
	std::string             name;
	std::string             role;
	std::string             request_id;
};
nlohmann::json ActorJson(const Actor& actor);
struct ZoneStartRequest {
	std::string zone;
	Actor actor;
};
// zone.start is {op, zone, instance:0, confirm:true} plus the standard actor fields on current senders.
// The legacy four-field envelope remains accepted during rolling upgrades.
bool ParseZoneStartRequest(const nlohmann::json& body, ZoneStartRequest& out, std::string& error);
// Refuses a request without a name or with a source other than web, cli or cli-local; cuts the rest to the audit
// columns' sizes.
bool ParseActor(const nlohmann::json& body, Actor& out, std::string& error);

// content.published (slice M4a): what one or more hs-control publishes need from world and the zones.
//
//   {"op": "content.published", "changesets": [ids], "version": N, "reloads": ["Loot", ...], "npc_types": [ids],
//    "spawn_groups": [ids], "spawn_zones": ["qeynos2", ...], "spawns": "next_boot" | "repop", "quests": bool,
//    "reset_quest_timers": bool, "summary": "one line", "gtid": "0-1-4711"}
//
// `gtid` (slice D5-13, hot-patch-ops.md 12.7): a GTID position at or after the publishes' commits (hs-control reads
// @@global.gtid_binlog_pos when it sends the request); world passes it to the zones in ServerOP_HsContentInvalidate,
// and a zone reading content from a replica waits for it. Optional: older senders leave it out.
//
// Every field but op is optional. `reloads` are the names common/hs_content_invalidate's ReloadTypeByName knows (the
// content reload types only). `spawn_zones` matter only with "spawns": "repop" (those zones are repopped); with
// next_boot the invalidated spawn groups take effect at each next respawn, so the zones are not kept.
// `reset_quest_timers` implies `quests`.
struct Published {
	std::set<uint32_t>       changesets;
	uint32_t                 version = 0;   // the highest journal version the publishes wrote; 0: none named
	uint64_t                 reload_mask = 0; // bit t: ServerReload::Type t
	std::set<uint32_t>       npc_types;
	std::set<uint32_t>       spawn_groups;
	std::vector<std::string> repop_zones; // in order of first appearance, distinct
	bool                     quests             = false;
	bool                     reset_quest_timers = false;
	std::string              summary;       // at most kMaxSummary bytes
	std::string              gtid;          // a GTID position (common/database/gtid_pos.h); "" when none
};
constexpr size_t   kMaxChangeSets = 4096;
constexpr size_t   kMaxReloads    = 64;
constexpr uint32_t kMaxPublishIds = 65536; // per id list, as ServerOP_HsContentInvalidate allows
constexpr size_t   kMaxZones      = 512;
constexpr size_t   kMaxSummary    = 200;

// Checks and reads the fields; false with `error` naming the first bad one. A longer summary is cut, not refused.
bool ParsePublished(const nlohmann::json& body, Published& out, std::string& error);
// The request's body, op included. ParsePublished of it gives `in` back.
nlohmann::json PublishedJson(const Published& in);
// One merged request for several pending publishes (hs-control's delivery, management.md "Delivery is persisted"):
// change sets, reload types, ids and repop zones united; quests and timer resets OR'd; the version the highest; the
// GTID positions merged;
// summaries joined with "; " (cut to kMaxSummary, ending in "..."). False, and `into` unchanged, when the union
// would pass a limit, or its request would not fit in one envelope (PublishedFits): the caller sends `from` in a
// request of its own.
bool MergePublished(Published& into, const Published& from);
// The request's JSON (PublishedJson, as sent) is at most kMaxJson bytes. The id limits alone do not bound it: two
// full id lists are about 1.4 MB.
bool PublishedFits(const Published& in);
// The one line GMs get for a publish when it carries no summary: "Content version 118 live: change sets #41, #42
// (Loot, 3 NPC types, quests)".
std::string PublishedSummary(const Published& in, uint32_t served_version);

// --- The request table (hs-control) ---

// Requests sent to world and waiting for their reply. Ids start at 1 and never repeat 0 (events carry 0). Time is
// passed in (milliseconds on any steady clock) so the tests drive it.
class PendingRequests {
public:
	struct Result {
		bool           answered = false; // false: no peer reply; request_sent distinguishes pre-send refusal
		bool           request_sent = false; // NodeLinks sets after encoding and before handing the request to transport
		bool           incompatible_protocol = false; // NodeLinks sets for a connected peer with an unknown node protocol
		Status         status   = Status::Failed;
		nlohmann::json body;             // the reply's object (answered)
		std::string    error;            // why not answered
	};
	using Done = std::function<void(Result)>;

	// A new id, recorded with its deadline.
	uint32_t Add(uint64_t now_ms, uint64_t timeout_ms, Done done);
	// Hands a reply to its request. False when no request has that id (late, after a timeout, or unknown).
	bool Resolve(uint32_t id, Status status, nlohmann::json body);
	// Fails the requests past their deadline. Returns how many.
	size_t Expire(uint64_t now_ms);
	// Fails every request (the link went down).
	size_t FailAll(const std::string& why);
	// Drops a request without calling it (it could not be sent; the caller answers itself).
	void Forget(uint32_t id);

	size_t Size() const { return m_pending.size(); }

private:
	struct Entry {
		uint64_t deadline_ms = 0;
		Done     done;
	};
	uint32_t                  m_next = 1;
	std::map<uint32_t, Entry> m_pending;
};

} // namespace hs::control::protocol
