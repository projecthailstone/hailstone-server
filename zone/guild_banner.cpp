#include "zone/guild_banner.h"

#include "common/eq_packet.h"
#include "common/eqemu_logsys.h"
#include "common/guilds.h"
#include "common/rulesys.h"
#include "common/strings.h"
#include "common/timer.h"
#include "zone/client.h"
#include "zone/entity.h"
#include "zone/guild_mgr.h"
#include "zone/zone.h"
#include "zone/zone_state_systems.h"
#include "zone/zonedb.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "zone/zone_globals.h"
#include "zone/zonedb.h"

namespace GuildBanner {

namespace {

struct Settings {
	uint32 kit_id           = 0;
	uint32 background       = 0;
	uint32 emblem           = 0;
	uint32 background_color = 0xffffff;
	uint32 emblem_color     = 0xffffff;
	bool   has_row          = false;
};

// Last plant per character (Timer::GetCurrentTime()), for Guild:BannerPlantCooldownSeconds.
thread_local std::map<uint32, uint32> g_last_plant_ms;

struct Planted {
	uint32 kit_id = NO_KIT;
	uint32 zone_id = 0;
	uint32 instance_id = 0;
	bool   present = false;
};

template <typename T>
void Put(std::vector<unsigned char>& b, size_t off, T v)
{
	if (off + sizeof(T) <= b.size()) {
		std::memcpy(b.data() + off, &v, sizeof(T));
	}
}

template <typename T>
T Get(const EQApplicationPacket* app, size_t off)
{
	T v{};
	if (off + sizeof(T) <= app->size) {
		std::memcpy(&v, app->pBuffer + off, sizeof(T));
	}
	return v;
}

void PutString(std::vector<unsigned char>& b, size_t off, size_t max_len, const std::string& s)
{
	if (off + max_len > b.size() || max_len == 0) {
		return;
	}
	const size_t n = std::min(s.size(), max_len - 1);
	std::memcpy(b.data() + off, s.data(), n);
}

void SendBuffer(Client* c, EmuOpcode op, const std::vector<unsigned char>& b)
{
	auto outapp = new EQApplicationPacket(op, static_cast<uint32>(b.size()));
	std::memcpy(outapp->pBuffer, b.data(), b.size());
	c->QueuePacket(outapp);
	safe_delete(outapp);
}

Settings LoadSettings(uint32 guild_id)
{
	Settings s;
	auto results = database.QueryDatabase(fmt::format(
		"SELECT kit_id, background, emblem, background_color, emblem_color FROM guild_banner_settings WHERE guild_id = {}",
		guild_id
	));
	if (results.Success() && results.RowCount() == 1) {
		auto row = results.begin();
		s.kit_id           = Strings::ToUnsignedInt(row[0]);
		s.background       = Strings::ToUnsignedInt(row[1]);
		s.emblem           = Strings::ToUnsignedInt(row[2]);
		s.background_color = Strings::ToUnsignedInt(row[3]) & 0xffffff;
		s.emblem_color     = Strings::ToUnsignedInt(row[4]) & 0xffffff;
		s.has_row          = true;
	}
	return s;
}

Planted LoadPlanted(uint32 guild_id)
{
	Planted p;
	auto results = database.QueryDatabase(fmt::format(
		"SELECT kit_id, zone_id, instance_id FROM guild_banner_planted WHERE guild_id = {}", guild_id
	));
	if (results.Success() && results.RowCount() == 1) {
		auto row      = results.begin();
		p.kit_id      = Strings::ToUnsignedInt(row[0]);
		p.zone_id     = Strings::ToUnsignedInt(row[1]);
		p.instance_id = Strings::ToUnsignedInt(row[2]);
		p.present     = true;
	}
	return p;
}

// Returns true when kit_id is a guild banner kit item; fills name.
bool LoadKit(uint32 kit_id, std::string& name)
{
	auto results = database.QueryDatabase(fmt::format(
		"SELECT `Name` FROM items WHERE id = {} AND itemtype = {}", kit_id, KIT_ITEM_TYPE
	));
	if (!results.Success() || results.RowCount() != 1) {
		return false;
	}
	name = results.begin()[0] ? results.begin()[0] : "";
	return true;
}

void SendStatus(Client* c, uint32 mode)
{
	std::vector<unsigned char> b(STATUS_SIZE, 0);
	Put<uint32>(b, 4, mode);
	Put<uint32>(b, 12, NO_KIT);
	Put<uint32>(b, 168, NO_KIT);

	if (Enabled() && c->IsInAGuild()) {
		const auto s = LoadSettings(c->GuildID());
		const auto p = LoadPlanted(c->GuildID());
		uint32 active = p.present ? p.kit_id : (s.has_row && s.kit_id ? s.kit_id : NO_KIT);
		std::string name;
		if (active != NO_KIT && !LoadKit(active, name)) {
			active = NO_KIT; // the kit item no longer exists
			name.clear();
		}
		Put<uint32>(b, 12, active);
		Put<uint32>(b, 16, 0);   // description id (no description source)
		Put<int32>(b, 20, 0);    // remaining ms: banners do not expire
		PutString(b, 24, 128, name);
		Put<uint32>(b, 168, p.present && active != NO_KIT ? p.kit_id : NO_KIT);
		Put<uint32>(b, 172, s.background);
		Put<uint32>(b, 176, s.emblem);
		Put<uint32>(b, 180, s.background_color);
		Put<uint32>(b, 184, s.emblem_color);
	}
	SendBuffer(c, OP_GuildBannerStatus, b);
}

void SendToken(Client* c)
{
	std::vector<unsigned char> b(80, 0);
	uint32 id = 0;
	std::string name;
	const uint32 required = RuleI(Guild, BannerModificationItemID);
	if (required) {
		id = c->CountItem(required) > 0 ? required : NO_KIT;
		if (!LoadKit(required, name)) {
			// not a kit-type item: look the name up without the type filter
			auto r = database.QueryDatabase(fmt::format("SELECT `Name` FROM items WHERE id = {}", required));
			if (r.Success() && r.RowCount() == 1 && r.begin()[0]) {
				name = r.begin()[0];
			}
		}
	}
	Put<uint32>(b, 8, id);
	PutString(b, 16, 64, name);
	SendBuffer(c, OP_GuildBannerModificationToken, b);
}

void SendKitList(Client* c, const std::vector<uint32>& owned, bool owned_only)
{
	struct Kit { uint32 id; std::string name; bool available; };
	std::vector<Kit> kits;

	if (Enabled()) {
		auto results = database.QueryDatabase(fmt::format(
			"SELECT id, `Name` FROM items WHERE itemtype = {} ORDER BY id LIMIT {}", KIT_ITEM_TYPE, MAX_KITS
		));
		if (results.Success()) {
			for (auto row = results.begin(); row != results.end(); ++row) {
				const uint32 id        = Strings::ToUnsignedInt(row[0]);
				const bool   available = std::find(owned.begin(), owned.end(), id) != owned.end();
				if (owned_only && !available) {
					continue;
				}
				kits.push_back({id, row[1] ? row[1] : "", available});
			}
		}
	}

	std::vector<unsigned char> b(KIT_HEADER_SIZE + kits.size() * KIT_RECORD_SIZE, 0);
	Put<uint32>(b, 4, static_cast<uint32>(kits.size()));
	Put<uint32>(b, 8, Enabled() ? static_cast<uint32>(std::max(0, RuleI(Guild, BannerBackgroundPatternCount))) : 0);
	Put<uint32>(b, 12, Enabled() ? static_cast<uint32>(std::max(0, RuleI(Guild, BannerEmblemPatternCount))) : 0);
	size_t off = KIT_HEADER_SIZE;
	for (const auto& k : kits) {
		Put<uint32>(b, off, k.id);
		PutString(b, off + 4, 128, k.name);
		Put<uint8>(b, off + 132, k.available ? 1 : 0);
		Put<uint32>(b, off + 133, 0); // description id
		off += KIT_RECORD_SIZE;
	}
	SendBuffer(c, OP_GuildBannerKitList, b);
}

void BroadcastPlanted(uint32 guild_id)
{
	std::vector<unsigned char> b(12, 0);
	Put<uint32>(b, 4, zone->GetZoneID());
	Put<uint32>(b, 8, guild_id);
	for (auto& e : entity_list.GetClientList()) {
		if (e.second) {
			SendBuffer(e.second, OP_GuildBannerPlanted, b);
		}
	}
}

void BroadcastPulledUp(uint32 guild_id)
{
	std::vector<unsigned char> b(8, 0);
	Put<uint32>(b, 4, guild_id);
	for (auto& e : entity_list.GetClientList()) {
		if (e.second) {
			SendBuffer(e.second, OP_GuildBannerPulledUp, b);
		}
	}
}

bool HasPermission(Client* c, GuildAction action)
{
	return c->IsInAGuild() && guild_mgr.CheckPermission(c->GuildID(), c->GuildRank(), action);
}

// Refuse: tell the player why and still answer with the current status so the client's request completes.
void Refuse(Client* c, const char* why)
{
	if (why && *why) {
		c->Message(Chat::Red, why);
	}
	SendStatus(c, STATUS_MODE_SETTLED);
}

} // namespace

bool Enabled()
{
	return RuleB(Guild, EnableBanners);
}

void HandleOpenWindow(Client* c, const EQApplicationPacket* app)
{
	if (!c->IsInAGuild()) {
		return;
	}
	SendToken(c);
	SendStatus(c, STATUS_MODE_SETTLED);
}

void HandleKitRequest(Client* c, const EQApplicationPacket* app)
{
	std::vector<uint32> owned;
	bool owned_only = true;
	if (app->size >= 141 && c->IsInAGuild() && Get<uint32>(app, 0) == c->CharacterID()) {
		owned_only = Get<uint8>(app, 4) != 0;
		const uint32 count = std::min<uint32>(Get<uint32>(app, 133), MAX_OWNED_KITS);
		for (uint32 i = 0; i < count; ++i) {
			const uint32 id = Get<uint32>(app, 5 + i * 4);
			// Only trust ids the character really holds.
			if (id && c->CountItem(id) > 0) {
				owned.push_back(id);
			}
		}
	}
	else {
		// malformed or foreign request: answer with an empty list
		SendKitList(c, owned, true);
		SendToken(c);
		return;
	}
	if (!c->IsInAGuild()) {
		owned.clear();
	}
	SendKitList(c, owned, owned_only);
	SendToken(c);
}

void HandleStatusRequest(Client* c, const EQApplicationPacket* app)
{
	// Reply for the requester's own guild only, whatever ids the packet carries.
	SendStatus(c, STATUS_MODE_SETTLED);
}

void HandleSave(Client* c, const EQApplicationPacket* app)
{
	if (!Enabled() || app->size < 24 || Get<uint32>(app, 0) != c->CharacterID()) {
		Refuse(c, nullptr);
		return;
	}
	if (!HasPermission(c, GUILD_ACTION_BANNER_CHANGE)) {
		Refuse(c, "You do not have permission to change the guild banner.");
		return;
	}

	const uint32 background = Get<uint32>(app, 4);
	const uint32 emblem     = Get<uint32>(app, 8);
	const uint32 bg_color   = Get<uint32>(app, 12) & 0xffffff;
	const uint32 em_color   = Get<uint32>(app, 16) & 0xffffff;
	const uint32 token      = Get<uint32>(app, 20);

	if (background >= static_cast<uint32>(std::max(0, RuleI(Guild, BannerBackgroundPatternCount))) ||
		emblem >= static_cast<uint32>(std::max(0, RuleI(Guild, BannerEmblemPatternCount)))) {
		Refuse(c, "That banner design is not available.");
		return;
	}

	const uint32 required = RuleI(Guild, BannerModificationItemID);
	if (required && (token != required || c->CountItem(required) == 0)) {
		SendToken(c);
		Refuse(c, "You do not have the item required to modify the guild banner.");
		return;
	}

	database.QueryDatabase(fmt::format(
		"INSERT INTO guild_banner_settings (guild_id, background, emblem, background_color, emblem_color) "
		"VALUES ({0}, {1}, {2}, {3}, {4}) ON DUPLICATE KEY UPDATE background = {1}, emblem = {2}, "
		"background_color = {3}, emblem_color = {4}",
		c->GuildID(), background, emblem, bg_color, em_color
	));
	SendStatus(c, STATUS_MODE_REFRESH);
}

void HandlePlant(Client* c, const EQApplicationPacket* app)
{
	if (!Enabled() || app->size < 82) {
		Refuse(c, nullptr);
		return;
	}
	if (!HasPermission(c, GUILD_ACTION_BANNER_PLANT)) {
		Refuse(c, "You do not have permission to plant the guild banner.");
		return;
	}

	const uint32 kit_id      = Get<uint32>(app, 0);
	const bool   from_list   = Get<uint8>(app, 80) != 0;
	const bool   reapply     = Get<uint8>(app, 81) != 0;
	const uint32 guild_id    = c->GuildID();

	if (reapply) {
		// Design was saved: the client asks us to apply it to the active banner. The style is read from the
		// settings table at status time, so there is nothing to change; just refresh the client.
		const auto p = LoadPlanted(guild_id);
		if (!p.present || p.kit_id != kit_id) {
			Refuse(c, nullptr);
			return;
		}
		SendStatus(c, STATUS_MODE_REFRESH);
		return;
	}

	// Each plant is two DB writes and a zone-wide packet: one per Guild:BannerPlantCooldownSeconds
	// per character (audit housing-15). Checked before anything is read.
	const uint32 cooldown_ms = static_cast<uint32>(std::max(0, RuleI(Guild, BannerPlantCooldownSeconds))) * 1000;
	const uint32 now_ms      = Timer::GetCurrentTime();
	if (cooldown_ms) {
		auto last = g_last_plant_ms.find(c->CharacterID());
		if (last != g_last_plant_ms.end() && now_ms - last->second < cooldown_ms) {
			Refuse(c, "You must wait a moment before planting the guild banner again.");
			return;
		}
	}
	for (auto z : Strings::Split(RuleS(Guild, BannerBlockedZones), ',')) {
		if (!Strings::Trim(z).empty() && Strings::EqualFold(z, zone->GetShortName())) {
			Refuse(c, "Guild banners cannot be planted in this zone.");
			return;
		}
	}

	std::string name;
	if (!LoadKit(kit_id, name)) {
		Refuse(c, "That is not a guild banner kit.");
		return;
	}

	// The guild's active kit (planted, or saved from an earlier plant). Moving it needs no kit; a
	// new kit becomes active by planting, which uses one up (Guild:BannerPlantConsumesKit).
	const auto   settings = LoadSettings(guild_id);
	const auto   planted  = LoadPlanted(guild_id);
	const uint32 active   = planted.present ? planted.kit_id : (settings.has_row ? settings.kit_id : 0);
	const bool   new_kit  = active != kit_id;
	if ((from_list || new_kit) && c->CountItem(kit_id) == 0) {
		Refuse(c, "You do not have that banner kit.");
		return;
	}
	g_last_plant_ms[c->CharacterID()] = now_ms;
	if (new_kit && RuleB(Guild, BannerPlantConsumesKit)) {
		c->RemoveItem(kit_id, 1);
	}

	const auto &previous = planted;
	const bool  pulled   = previous.present && previous.zone_id == zone->GetZoneID() &&
						  previous.instance_id == static_cast<uint32>(zone->GetInstanceID());

	database.QueryDatabase(fmt::format(
		"REPLACE INTO guild_banner_planted (guild_id, kit_id, zone_id, instance_id, x, y, z, heading, planted_by) "
		"VALUES ({}, {}, {}, {}, {}, {}, {}, {}, {})",
		guild_id, kit_id, zone->GetZoneID(), zone->GetInstanceID(), c->GetX(), c->GetY(), c->GetZ(),
		c->GetHeading(), c->CharacterID()
	));
	database.QueryDatabase(fmt::format(
		"INSERT INTO guild_banner_settings (guild_id, kit_id) VALUES ({0}, {1}) "
		"ON DUPLICATE KEY UPDATE kit_id = {1}",
		guild_id, kit_id
	));

	if (pulled) {
		BroadcastPulledUp(guild_id);
	}
	BroadcastPlanted(guild_id);
	SendStatus(c, STATUS_MODE_REFRESH);
}

void HandleRemove(Client* c, const EQApplicationPacket* app)
{
	if (!Enabled() || app->size < 8) {
		Refuse(c, nullptr);
		return;
	}
	if (!HasPermission(c, GUILD_ACTION_BANNER_REMOVE)) {
		Refuse(c, "You do not have permission to remove the guild banner.");
		return;
	}
	// A guild may only remove its own banner.
	if (Get<uint32>(app, 4) != c->GuildID()) {
		Refuse(c, nullptr);
		return;
	}

	const auto p = LoadPlanted(c->GuildID());
	if (!p.present) {
		Refuse(c, nullptr);
		return;
	}
	database.QueryDatabase(fmt::format("DELETE FROM guild_banner_planted WHERE guild_id = {}", c->GuildID()));
	if (p.zone_id == zone->GetZoneID() && p.instance_id == static_cast<uint32>(zone->GetInstanceID())) {
		BroadcastPulledUp(c->GuildID());
	}
	SendStatus(c, STATUS_MODE_REFRESH);
}

} // namespace GuildBanner

// Zone state (docs/server/zone-state.md 2.5, slice S5-10): the plant cooldown per character, as an age.
namespace hs::zone_state {

void GatherGuildBanners(SystemsState &out)
{
	const uint32 now = Timer::GetCurrentTime();
	for (const auto &[cid, at] : GuildBanner::g_last_plant_ms) {
		out.banner_plants[cid] = now - at;
	}
}

void ApplyGuildBanners(const SystemsState &in, Notes &)
{
	const uint32 now = Timer::GetCurrentTime();
	GuildBanner::g_last_plant_ms.clear();
	for (const auto &[cid, age] : in.banner_plants) {
		GuildBanner::g_last_plant_ms[cid] = now - age; // modulo 2^32: the cooldown check subtracts it back
	}
}

} // namespace hs::zone_state
