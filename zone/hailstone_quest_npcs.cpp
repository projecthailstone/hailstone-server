#include "zone/hailstone_quest_npcs.h"

#include "common/content_feed.h"
#include "common/database/script_store.h"
#include "common/eq_packet.h"
#include "common/eqemu_logsys.h"
#include "common/emu_opcodes.h"
#include "common/features.h"
#include "common/hailstone/quest_npcs.h"
#include "common/path_manager.h"
#include "common/rulesys.h"
#include "common/timer.h"
#include "zone/client.h"
#include "zone/entity.h"
#include "zone/npc.h"
#include "zone/quest_data.h"
#include "zone/zone.h"
#include "zone/zone_content_feed.h"
#include "zone/zonedb.h"

#include "fmt/format.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <map>
#include <optional>
#include <set>
#include <unordered_map>
#include <utility>
#include <vector>

#include "zone/zone_globals.h"

namespace HsQuestNpcs {

namespace {

struct Cache {
	bool               built   = false;
	bool               stale   = true;
	bool               pending = false; // MarkStale() while a client had asked: rebuild and push at Process()
	uint32             zone_id = 0;     // the zone the list is for: a static zone process boots other zones
	uint32             instance_id = 0;
	uint16             version = 0;
	std::vector<uint8> bytes;
};

Cache& TheCache()
{
	thread_local static Cache c; // per zone thread (H5-3b)
	return c;
}

// The NPC types of this zone: the spawn tables' for this zone and version (hailstone.lua's query), and the NPCs
// alive now (spawned by quests, or from a spawn group of another version). By id, with their npc_types name.
std::vector<std::pair<uint32, std::string>> ZoneNpcTypes()
{
	std::vector<std::pair<uint32, std::string>> out;
	std::set<uint32>                            seen;
	auto add = [&](uint32 id, const char *name) {
		if (id != 0 && name && name[0] && seen.insert(id).second) {
			out.emplace_back(id, name);
		}
	};

	auto r = content_db.QueryDatabase(fmt::format(
		"SELECT DISTINCT nt.id, nt.name FROM spawn2 s JOIN spawnentry se ON se.spawngroupID = s.spawngroupID "
		"JOIN npc_types nt ON nt.id = se.npcID WHERE s.zone = '{}' AND (s.version = {} OR s.version = -1)",
		content_db.Escape(zone->GetShortName()), zone->GetInstanceVersion()
	));
	if (r.Success()) {
		for (auto row = r.begin(); row != r.end(); ++row) {
			add(row[0] ? static_cast<uint32>(std::strtoul(row[0], nullptr, 10)) : 0, row[1]);
		}
	}
	else {
		LogError("Quest NPCs: the spawn tables of [{}] could not be read", zone->GetShortName());
	}

	// by the npc_types name, as GetQIByNPCQuest looks a script up (LoadNPCTypesData, cached by the zone), not the
	// NPC's own copy of its type, which a quest may have renamed
	for (const auto &[entity_id, npc] : entity_list.GetNPCList()) {
		if (!npc || seen.count(npc->GetNPCTypeID())) {
			continue;
		}
		const uint32 id = npc->GetNPCTypeID();
		if (id == ZONE_CONTROLLER_NPC_ID) {
			add(id, "zone_controller");
		}
		else if (const auto *type = content_db.LoadNPCTypesData(id)) {
			add(id, type->name);
		}
	}
	return out;
}

// The script the zone would run as an NPC type's own (hs::questnpcs::FindScript): its handler mask and the quest
// data it names; nullopt when it has none or runs a default. `files` keeps the scripts read from disk during one
// build (quests load from disk, or a path outside the store's folders); nullopt there is a file that does not exist.
std::optional<hs::questnpcs::Script> NpcScript(
	const std::vector<std::string>                                          &dirs,
	const std::vector<std::string>                                          &stems,
	const std::vector<std::string>                                          &defaults,
	std::unordered_map<std::string, std::optional<hs::questnpcs::Script>> &files
)
{
	using hs::questnpcs::Script;
	auto &store = hs::quests::ScriptStore::Instance();
	return hs::questnpcs::FindScript(dirs, stems, defaults, [&](const std::string &path) -> std::optional<Script> {
		if (store.Enabled()) {
			const auto key = store.Key(path);
			if (!key.empty()) {
				const auto stored = store.Resolve(key);
				if (stored.empty()) {
					return std::nullopt;
				}
				return Script{store.HandlersOf(stored), store.DataNameOf(stored)};
			}
		}
		auto known = files.find(path);
		if (known != files.end()) {
			return known->second;
		}
		std::optional<Script> script;
		if (store.Exists(path)) {
			std::string body;
			script = store.Read(path, body)
				? Script{hs::quests::ScriptStore::Handlers(body), hs::quests::ScriptStore::DataName(body)}
				: Script{};
		}
		files.emplace(path, script);
		return script;
	});
}

// DataFlags (quest-data.md 10, slice Q10) of these quest data names, as the zone plays them. A name this quest state
// has read takes the flags of the version it holds (ZoneQuests::Running), so the list follows the swap, never a
// version the zone refused or has not swapped in yet; a name it holds nothing for (unpublished, deleted, refused)
// gives nothing. The rest (no script loaded has named them yet) take hs_quest_published's live rows, which is what
// their scripts will read when they load: one query per 500 names. When that read fails it is logged, and those names
// give nothing past the batches read.
std::map<std::string, uint8> QuestDataFlags(const std::set<std::string> &names, size_t &published)
{
	std::map<std::string, uint8> out;
	std::vector<std::string>     unread;
	const auto                  &quests = hs::quests::data::ZoneQuests::Instance();
	for (const auto &name : names) {
		bool say = false, trade = false;
		if (quests.Running(name, say, trade)) {
			out[name] = hs::questnpcs::DataFlags(trade, say);
		}
		else {
			unread.push_back(name);
		}
	}
	published = 0;
	if (unread.empty()) {
		return out;
	}
	std::map<std::string, uint8> rows;
	const bool ok = hs::questnpcs::PublishedDataFlags(
		unread,
		[](const std::string &s) { return content_db.Escape(s); },
		[](const std::string &sql, std::vector<hs::questnpcs::PublishedFlagsRow> &got) {
			auto r = content_db.QueryDatabase(sql);
			if (!r.Success()) {
				return false;
			}
			for (auto row = r.begin(); row != r.end(); ++row) {
				hs::questnpcs::PublishedFlagsRow p;
				p.name      = row[0] ? row[0] : "";
				p.has_trade = row[1] && std::atoi(row[1]) != 0;
				p.has_say   = row[2] && std::atoi(row[2]) != 0;
				got.push_back(std::move(p));
			}
			return true;
		},
		rows
	);
	if (!ok) {
		LogWarning(
			"Quest NPCs: the published quest data could not be read; of [{}] quest data names no script has loaded "
			"yet, [{}] were read, the rest are listed by their Lua",
			unread.size(), rows.size()
		);
	}
	published = rows.size();
	out.insert(rows.begin(), rows.end());
	return out;
}

void Build()
{
	auto &c = TheCache();
	const auto started = std::chrono::steady_clock::now();

	const std::string zone_name = zone->GetShortName();
	const uint16      version   = zone->GetInstanceVersion();
	const auto        npcs      = ZoneNpcTypes();
	const auto        dirs      = PathManager::Instance()->GetQuestPaths();

	const auto        defaults  = hs::questnpcs::DefaultStems(zone_name, version);

	// the scripts first, then one read of the quest data they name: flags = handlers | DataFlags(data_name)
	std::vector<std::pair<std::string, std::optional<hs::questnpcs::Script>>> scripts;
	std::unordered_map<std::string, std::optional<hs::questnpcs::Script>>     files;
	std::set<std::string>                                                     data_names;
	scripts.reserve(npcs.size());
	for (const auto &[id, name] : npcs) {
		const auto stems  = hs::questnpcs::CandidateStems(zone_name, version, id, name);
		auto       script = NpcScript(dirs, stems, defaults, files);
		if (script && !script->data_name.empty()) {
			data_names.insert(script->data_name);
		}
		scripts.emplace_back(name, std::move(script));
	}
	size_t     published = 0;
	const auto data      = QuestDataFlags(data_names, published);

	std::vector<std::pair<std::string, uint8>> found;
	found.reserve(scripts.size());
	for (const auto &[name, script] : scripts) {
		found.emplace_back(name, script ? hs::questnpcs::Flags(*script, data) : 0);
	}
	const auto list = hs::questnpcs::Merge(found);

	c.bytes       = hs::questnpcs::Encode(list);
	c.built       = true;
	c.stale       = false;
	c.zone_id     = zone->GetZoneID();
	c.instance_id = zone->GetInstanceID();
	c.version     = version;

	const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
	LogInfo(
		"Quest NPCs of [{}] version [{}]: [{}] of [{}] NPC types ([{}] quest data names, [{}] as the zone holds them, "
		"[{}] read from the published rows), [{}] ms",
		zone_name, version, list.size(), npcs.size(), data_names.size(), data.size() - published, published, ms.count()
	);
}

// Built for this zone and current.
bool Current()
{
	const auto &c = TheCache();
	return c.built && !c.stale && c.zone_id == zone->GetZoneID() && c.instance_id == zone->GetInstanceID() &&
	       c.version == zone->GetInstanceVersion();
}

void Send(Client *client, const std::vector<uint8> &bytes)
{
	EQApplicationPacket packet(OP_HsQuestNpcs, static_cast<uint32>(bytes.size()));
	memcpy(packet.pBuffer, bytes.data(), bytes.size());
	client->QueuePacket(&packet);
}

bool AnyoneAsked()
{
	for (const auto &[id, client] : entity_list.GetClientList()) {
		if (client && client->HsQuestNpcsAsked()) {
			return true;
		}
	}
	return false;
}

} // namespace

void Init()
{
	// any content version: quest data (domain 22, through DataFlags), and versions that moved without naming their
	// domains
	for (uint8 d = 1; d <= hs::content::kLastDomain; ++d) {
		if (hs::content::KnownDomain(d)) {
			hs::content::zone::OnDomainChanged(d, [] { MarkStale(); });
		}
	}
	// and when the zone starts running new quest data (quest-data.md 10): the swap that changed a quest's rules
	hs::quests::data::ZoneQuests::Instance().SetOnSwap([] { MarkStale(); });
}

void MarkStale()
{
	auto &c = TheCache();
	c.stale = true;
	if (zone && AnyoneAsked()) {
		c.pending = true;
	}
}

void Process()
{
	auto &c = TheCache();
	if (!c.pending || !zone || !zone->IsLoaded()) {
		return;
	}
	c.pending = false;
	if (!RuleB(Zone, HailstoneQuestNpcs)) {
		return;
	}
	const auto before = c.bytes;
	const bool had    = c.built;
	Build();
	if (had && before == c.bytes) {
		return;
	}
	for (const auto &[id, client] : entity_list.GetClientList()) {
		if (client && client->HsQuestNpcsAsked()) {
			Send(client, c.bytes);
		}
	}
}

void HandleRequest(Client *c, const EQApplicationPacket *app)
{
	// counted before anything else, a bad request too: a flood is dropped, logged once a window
	if (!c->HsQuestNpcsWindow().Allow(Timer::GetCurrentTime())) {
		if (c->HsQuestNpcsWindow().FirstOver()) {
			LogInfo(
				"[{}] asks for the quest NPCs too fast; the rest of [{}] s are dropped",
				c->GetCleanName(),
				hs::questnpcs::kWindowSeconds
			);
		}
		return;
	}
	if (!hs::questnpcs::ValidRequest(app->pBuffer, app->size)) {
		LogInfo("[{}] sent a quest NPC request of size [{}] without the HSQN magic", c->GetCleanName(), app->size);
		return;
	}
	if (!RuleB(Zone, HailstoneQuestNpcs) || !zone || !zone->IsLoaded()) {
		return;
	}
	if (!Current()) {
		Build();
	}
	c->SetHsQuestNpcsAsked();
	Send(c, TheCache().bytes);
}

} // namespace HsQuestNpcs
