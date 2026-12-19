/*
	Player housing (real estate) for the RoF2 client.

	Ported from The Second Calling community release (GPL-3), zone/housing.cpp. See housing.h for what
	was kept and what was left out. The wire layouts follow the Hailstone client's
	docs/protocol/rof2-packets.md "Real estate"; where the fork wrote something else the comment says so.

	Item identity: a placed or stored item lives in a `house_object` row, and the row's id is its
	identity. Its 16-digit key on the wire is that id. An item still in a player's inventory is found by
	the serial number stock EQEmu already sends in the item header (ItemInstance::GetSerialNumber), which
	the client echoes back in the place and store requests. No permanent item GUID is needed.
*/
#include "zone/housing.h"

#include "common/eq_packet_structs.h"
#include "common/rulesys.h"
#include "common/strings.h"
#include "common/timer.h"
#include "zone/client.h"
#include "zone/entity.h"
#include "zone/fellowship.h"
#include "zone/guild_mgr.h"
#include "zone/guild_war.h"
#include "zone/npc.h"
#include "zone/zone.h"
#include "zone/zone_state_systems.h"
#include "zone/zonedb.h"

#include <fmt/format.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "zone/zone_globals.h"

namespace {

// ---------------------------------------------------------------------------------------------
// Pending transfer offers. A 0x507f request records that plot P was offered by owner O to player R;
// an accept (0x5a63) is only honored if it comes from exactly that recipient R for that plot P
// before the offer expires, and only while O still owns P (the accept's UPDATE requires it), so an
// offer left over from before a sale cannot take a later buyer's plot (audit housing-1). Keyed by
// plot id. Offers are also dropped when the plot is sold, bought or transferred in this process.
struct PendingTransfer {
	uint32 recipient{};  // character id the offer was made to
	uint32 offerer{};    // character id of the owner who made it
	uint32 expires_ms{}; // Timer::GetCurrentTime() deadline
};
thread_local std::map<uint32, PendingTransfer> g_pending_transfers;

// The client keeps the offer's prompt up for 5 minutes (hailstone-client
// src/net/game_connection_real_estate.cpp:291, c.timeout_ms = 300000); the offer lives as long.
constexpr uint32 kTransferOfferMs = 300000;

bool TransferExpired(const PendingTransfer &t)
{
	return static_cast<int32>(Timer::GetCurrentTime() - t.expires_ms) >= 0;
}

// Occupancy per character: the plot they are near, whether they are inside its volume, and whether
// they may enter it (evaluated when the plot changes or when they step inside). Audit housing-5.
struct Occupancy {
	uint32 plot_id{};
	bool   inside{};
	bool   may_enter{true};
};
thread_local std::map<uint32, Occupancy> g_occupancy;

// Last real-estate travel per character (Timer::GetCurrentTime()), for Housing:TravelCooldownSeconds.
thread_local std::map<uint32, uint32> g_last_travel_ms;

// ---------------------------------------------------------------------------------------------
// Wire helpers. Little-endian, as every supported platform is.

void PutU8(std::vector<uint8> &b, uint8 v) { b.push_back(v); }

void PutU16(std::vector<uint8> &b, uint16 v)
{
	b.push_back(static_cast<uint8>(v & 0xff));
	b.push_back(static_cast<uint8>(v >> 8));
}

void PutU32(std::vector<uint8> &b, uint32 v)
{
	for (int i = 0; i < 4; ++i) {
		b.push_back(static_cast<uint8>((v >> (8 * i)) & 0xff));
	}
}

void PutU64(std::vector<uint8> &b, uint64 v)
{
	for (int i = 0; i < 8; ++i) {
		b.push_back(static_cast<uint8>((v >> (8 * i)) & 0xff));
	}
}

void PutFloat(std::vector<uint8> &b, float f)
{
	uint32 v;
	memcpy(&v, &f, sizeof(v));
	PutU32(b, v);
}

void PutDouble(std::vector<uint8> &b, double d)
{
	uint64 v;
	memcpy(&v, &d, sizeof(v));
	PutU64(b, v);
}

// SerializeBuffer_ReadCXStr: u32 byte count, then the bytes. The fork counted and sent a trailing
// NUL; the Hailstone client's docs say the string carries none, and that is what goes out here.
void PutLStr(std::vector<uint8> &b, const std::string &s)
{
	PutU32(b, static_cast<uint32>(s.size()));
	b.insert(b.end(), s.begin(), s.end());
}

void PutCString(std::vector<uint8> &b, const std::string &s, size_t max_len)
{
	const size_t n = std::min(s.size(), max_len);
	b.insert(b.end(), s.begin(), s.begin() + static_cast<std::ptrdiff_t>(n));
	b.push_back(0);
}

uint32 ReadU32(const unsigned char *body, uint32 offset)
{
	uint32 v = 0;
	memcpy(&v, body + offset, sizeof(v));
	return v;
}

std::string Col(MySQLRequestRow row, int i)
{
	return row[i] ? std::string(row[i]) : std::string();
}

uint32 ColU32(MySQLRequestRow row, int i) { return Strings::ToUnsignedInt(Col(row, i)); }
uint64 ColU64(MySQLRequestRow row, int i) { return Strings::ToUnsignedBigInt(Col(row, i)); }
float ColF(MySQLRequestRow row, int i) { return Strings::ToFloat(Col(row, i)); }

void Queue(Client *c, EmuOpcode op, const std::vector<uint8> &body)
{
	auto out = new EQApplicationPacket(op, static_cast<uint32>(body.size()));
	if (!body.empty()) {
		memcpy(out->pBuffer, body.data(), body.size());
	}
	c->QueuePacket(out);
	safe_delete(out);
}

void QueueAll(EmuOpcode op, const std::vector<uint8> &body)
{
	for (const auto &e : entity_list.GetClientList()) {
		if (e.second && Housing::Enabled(e.second)) {
			Queue(e.second, op, body);
		}
	}
}

std::string ObjectKey(uint32 object_id) { return fmt::format("{:016}", object_id); }

// The 16 digits the client echoes back: an item's serial, or a stored object's key.
uint32 ParseKey(const unsigned char *body)
{
	char text[17] = {0};
	memcpy(text, body, 16);
	return Strings::ToUnsignedInt(std::string(text));
}

// ---------------------------------------------------------------------------------------------
// Result codes on 0x1228 (eqstr ids in the comments, as the client prints them).

namespace Result {
	constexpr uint32 Success       = 0;
	constexpr uint32 OutOfSync     = 0x09; // 5226 "The item was not found ... out of sync with the zone."
	constexpr uint32 Full          = 0x0A; // 5219 "... because the real estate is full."
	constexpr uint32 WrongEstate   = 0x11; // 5220 "You can't put that item in this real estate."
	constexpr uint32 EmptyBagsOnly = 0x13; // 5229 "You can only do this with empty containers."
	constexpr uint32 OwnerOnly     = 0x17; // 5251 "This can only be done by the owner of the property."
	constexpr uint32 NotInThisZone = 0x23; // 5250 "You cannot place that item in this zone."
	constexpr uint32 PlaceableOnly = 0x24; // 5230 "You can only do this with placeable items. ..."
	constexpr uint32 Generic       = 0x63; // not listed -> 5223 "Your real estate item request failed."
}

void SendResult(Client *c, uint32 code)
{
	std::vector<uint8> b;
	PutU32(b, code);
	Queue(c, OP_RealEstateResult, b);
}

// A placement session that ends without an object: 0x6213 (any body) stops placement mode, then the
// code prints its line and releases the client's request latch. Code 0 alone would also stop it,
// but tells the player nothing.
void CancelPlacement(Client *c, uint32 code)
{
	Queue(c, OP_RealEstatePlaceStop, std::vector<uint8>(4, 0));
	SendResult(c, code);
}

// ---------------------------------------------------------------------------------------------
// The catalog: definitions and their cost sets. Definitions change only through the database, so
// one copy per zone process, reloaded after five minutes.

thread_local std::vector<HousingDefinition> g_catalog;
thread_local uint32                         g_catalog_ms     = 0;
thread_local bool                           g_catalog_loaded = false;
constexpr uint32               kCatalogMaxAgeMs = 5 * 60 * 1000;

void LoadCosts(HousingDefinition &d)
{
	d.costs.clear();
	if (!d.PriceSetId() && !d.UpkeepSetId()) {
		return;
	}
	auto r = database.QueryDatabase(fmt::format(
		"SELECT `id`, `cost_set_id`, `display_currency`, `display_b`, `display_amount`, "
		"`charge_currency`, `charge_amount`, `period_days` FROM `house_cost` "
		"WHERE `cost_set_id` <> 0 AND `cost_set_id` IN ({}, {}) ORDER BY `cost_set_id`, `sort_order`, `id`",
		d.PriceSetId(), d.UpkeepSetId()));
	if (!r.Success()) {
		return;
	}
	for (auto row = r.begin(); row != r.end(); ++row) {
		HousingCost cost;
		cost.id               = ColU32(row, 0);
		cost.set_id           = ColU32(row, 1);
		cost.display_currency = ColU32(row, 2);
		cost.display_b        = ColU32(row, 3);
		cost.display_amount   = ColU64(row, 4);
		cost.charge_currency  = ColU32(row, 5);
		cost.charge_amount    = ColU64(row, 6);
		cost.period_days      = ColU32(row, 7);
		d.costs.push_back(cost);
	}
}

const std::vector<HousingDefinition> &Catalog()
{
	if (g_catalog_loaded && Timer::GetCurrentTime() - g_catalog_ms <= kCatalogMaxAgeMs) {
		return g_catalog;
	}
	auto r = database.QueryDatabase(
		"SELECT `id`, `name`, `capacity`, `vault_capacity`, `pet_capacity`, "
		"`f01`,`f02`,`f03`,`f06`,`f07`,`f08`,`f09`,`f10`,`f11`,`f13`,`f14`,`f15`,`f16` "
		"FROM `house_definition` ORDER BY `id`");
	if (!r.Success()) {
		return g_catalog; // keep the last good copy; try again next time
	}
	std::vector<HousingDefinition> defs;
	for (auto row = r.begin(); row != r.end(); ++row) {
		HousingDefinition d;
		d.id             = ColU32(row, 0);
		d.name           = Col(row, 1);
		d.capacity       = ColU32(row, 2);
		d.vault_capacity = ColU32(row, 3);
		d.pet_capacity   = ColU32(row, 4);
		d.f01            = ColU32(row, 5);
		d.f02            = ColU32(row, 6);
		d.f03            = ColU32(row, 7);
		d.f06            = ColU32(row, 8);
		d.f07            = ColU32(row, 9);
		d.f08            = ColU32(row, 10);
		d.f09            = ColU32(row, 11);
		d.f10            = ColU32(row, 12);
		d.f11            = ColU32(row, 13);
		d.f13            = ColU32(row, 14);
		d.f14            = ColU32(row, 15);
		d.f15            = ColU32(row, 16);
		d.f16            = ColU32(row, 17);
		LoadCosts(d);
		defs.push_back(std::move(d));
	}
	g_catalog        = std::move(defs);
	g_catalog_ms     = Timer::GetCurrentTime();
	g_catalog_loaded = true;
	return g_catalog;
}

const HousingDefinition *FindDefinition(uint32 id)
{
	for (const auto &d : Catalog()) {
		if (d.id == id) {
			return &d;
		}
	}
	return nullptr;
}

// Type f09: 4 plot, 5 neighborhood, 8 guild plot (2 / 3 halls and houses, 7 crates: not ported).
bool IsGuildPlotDefinition(uint32 def_id)
{
	const auto *d = FindDefinition(def_id);
	return d && d->f09 == 8;
}

// 0x2698: the whole catalog. Every 0x2698 replaces what the client holds, so it always carries
// every definition and one combined cost section (a set shared by definitions goes out once).
void SendCatalog(Client *c)
{
	const auto &defs = Catalog();
	if (defs.empty()) {
		return; // an empty catalog would wipe the client's
	}
	const bool upkeep_free = RuleB(Housing, UpkeepFree);

	std::vector<uint8> b;
	PutU32(b, static_cast<uint32>(defs.size()));
	for (const auto &d : defs) {
		PutU32(b, d.id);
		PutU32(b, d.f01);
		PutU32(b, d.f02);
		PutU32(b, d.f03);
		PutU32(b, d.capacity);
		PutU32(b, d.vault_capacity);
		PutU32(b, d.f06);
		PutU32(b, d.f07);
		PutU32(b, d.f08);
		PutU32(b, d.f09);
		PutU32(b, d.f10);
		PutLStr(b, d.name);
		PutU32(b, d.f11);
		PutU32(b, d.pet_capacity);
		PutU32(b, d.f13);
		PutU32(b, d.f14);
		PutU32(b, d.f15);
		PutU32(b, d.f16);
		PutU32(b, 0); // child definition ids: none (child estates are not ported)
	}

	// With free upkeep the upkeep sets show 0 (a set that is also some definition's price keeps its amount).
	std::set<uint32> price_sets;
	for (const auto &d : defs) {
		if (d.PriceSetId()) {
			price_sets.insert(d.PriceSetId());
		}
	}

	std::map<uint32, std::vector<const HousingCost *>> sets;
	for (const auto &d : defs) {
		for (const auto &cost : d.costs) {
			auto &v = sets[cost.set_id];
			if (std::none_of(v.begin(), v.end(), [&](const HousingCost *x) { return x->id == cost.id; })) {
				v.push_back(&cost);
			}
		}
	}
	PutU32(b, static_cast<uint32>(sets.size()));
	for (const auto &s : sets) {
		const bool zeroed = upkeep_free && !price_sets.count(s.first);
		PutU32(b, s.first);
		PutU32(b, static_cast<uint32>(s.second.size()));
		for (const auto *cost : s.second) {
			PutU32(b, cost->id);
			PutU32(b, 1); // one leaf per entry
			PutU32(b, cost->display_currency);
			PutU32(b, cost->display_b);
			PutU64(b, zeroed ? 0 : cost->display_amount);
		}
	}
	Queue(c, OP_RealEstateDefinitions, b);
}

// ---------------------------------------------------------------------------------------------
// Neighborhoods and plots.

// The neighborhood estate's id is this base + house_neighborhood.id (no row of its own).
constexpr uint32 kNeighborhoodEstateBase    = 900000;
constexpr uint32 kNeighborhoodDefinitionId  = 2;

uint32 CurrentNeighborhoodId()
{
	if (!zone) {
		return 0;
	}
	// per zone thread (H5-3b)
	thread_local static uint32 cached_hood     = 0;
	thread_local static uint32 cached_zone     = 0;
	thread_local static uint32 cached_instance = 0xFFFFFFFFu;
	if (cached_zone == zone->GetZoneID() && cached_instance == zone->GetInstanceID()) {
		return cached_hood;
	}
	auto r = database.QueryDatabase(fmt::format(
		"SELECT `id` FROM `house_neighborhood` WHERE `zone` = '{}' AND `instance_id` = {} LIMIT 1",
		Strings::Escape(zone->GetShortName()), zone->GetInstanceID()));
	cached_zone     = zone->GetZoneID();
	cached_instance = zone->GetInstanceID();
	cached_hood     = (r.Success() && r.RowCount()) ? ColU32(r.begin(), 0) : 0;
	return cached_hood;
}

std::string NeighborhoodName(uint32 hood)
{
	thread_local static std::map<uint32, std::string> cache; // per zone thread (H5-3b)
	auto it = cache.find(hood);
	if (it != cache.end()) {
		return it->second;
	}
	std::string name;
	auto r = database.QueryDatabase(fmt::format("SELECT `name` FROM `house_neighborhood` WHERE `id` = {}", hood));
	if (r.Success() && r.RowCount()) {
		name = Col(r.begin(), 0);
	}
	return cache.emplace(hood, name).first->second;
}

// The guild a guild neighborhood belongs to (house_neighborhood.owner_type 8), 0 for a public one.
uint32 NeighborhoodGuild(uint32 hood)
{
	if (!hood) {
		return 0;
	}
	auto r = database.QueryDatabase(fmt::format(
		"SELECT `owner_id` FROM `house_neighborhood` WHERE `id` = {} AND `owner_type` = 8", hood));
	return (r.Success() && r.RowCount()) ? ColU32(r.begin(), 0) : 0;
}

std::string WithNeighborhood(const std::string &address, uint32 hood)
{
	const std::string name = NeighborhoodName(hood);
	if (name.empty() || address.empty() || address.find(name) != std::string::npos) {
		return address;
	}
	return name + ", " + address;
}

const char *kPlotColumns =
	"`id`, `definition_id`, `address`, `owner_type`, `owner_id`, `owner_name`, `x`, `y`, `z`, "
	"`escrow_balance`, `neighborhood_id`, COALESCE(UNIX_TIMESTAMP(`expired_since`), 0), `opt_out`";

void ParsePlot(MySQLRequestRow row, HousingPlot &p)
{
	p.id              = ColU32(row, 0);
	p.definition_id   = ColU32(row, 1);
	p.owner_type      = static_cast<uint8>(ColU32(row, 3));
	p.owner_id        = ColU32(row, 4);
	p.owner_name      = Col(row, 5);
	p.x               = ColF(row, 6);
	p.y               = ColF(row, 7);
	p.z               = ColF(row, 8);
	p.escrow_balance  = ColU64(row, 9);
	p.neighborhood_id = ColU32(row, 10);
	p.address         = WithNeighborhood(Col(row, 2), p.neighborhood_id);
	p.expired_at      = static_cast<uint32>(ColU64(row, 11));
	p.opt_out         = static_cast<uint8>(ColU32(row, 12));
}

bool LoadPlotWhere(const std::string &where, HousingPlot &out)
{
	auto r = database.QueryDatabase(fmt::format("SELECT {} FROM `house_plot` WHERE {} LIMIT 1", kPlotColumns, where));
	if (!r.Success() || !r.RowCount()) {
		return false;
	}
	ParsePlot(r.begin(), out);
	return true;
}

bool LoadPlotById(uint32 id, HousingPlot &out)
{
	return id && LoadPlotWhere(fmt::format("`id` = {}", id), out);
}

// The plots of this zone (and neighborhood instance), with each lot square's heading.
thread_local std::vector<HousingPlot>  g_zone_plots;
thread_local std::map<uint32, float>   g_plot_rot_rad;
thread_local bool                      g_zone_plots_loaded = false;

const std::vector<HousingPlot> &ZonePlots()
{
	if (g_zone_plots_loaded || !zone) {
		return g_zone_plots;
	}
	g_zone_plots_loaded = true;
	g_zone_plots.clear();
	g_plot_rot_rad.clear();

	const uint32 hood = CurrentNeighborhoodId();
	if (!hood) {
		return g_zone_plots; // plots exist only in a neighborhood here
	}
	auto r = database.QueryDatabase(fmt::format(
		"SELECT {} FROM `house_plot` WHERE `zone` = '{}' AND `neighborhood_id` = {}",
		kPlotColumns, Strings::Escape(zone->GetShortName()), hood));
	if (!r.Success()) {
		return g_zone_plots;
	}
	for (auto row = r.begin(); row != r.end(); ++row) {
		HousingPlot p;
		ParsePlot(row, p);
		g_zone_plots.push_back(p);
	}

	// The lot square door standing on the plot gives the lot's rotation (heading 0-512).
	auto doors = database.QueryDatabase(fmt::format(
		"SELECT `pos_x`, `pos_y`, `heading` FROM `doors` WHERE `zone` = '{}' AND `version` = {} AND `opentype` = 160",
		Strings::Escape(zone->GetShortName()), zone->GetInstanceVersion()));
	if (doors.Success()) {
		for (const auto &p : g_zone_plots) {
			float best = 25.0f; // within 5 units
			for (auto d = doors.begin(); d != doors.end(); ++d) {
				const float dx = ColF(d, 0) - p.x, dy = ColF(d, 1) - p.y;
				if (dx * dx + dy * dy < best) {
					best                = dx * dx + dy * dy;
					g_plot_rot_rad[p.id] = ColF(d, 2) * (2.0f * 3.14159265f / 512.0f);
				}
			}
		}
	}
	return g_zone_plots;
}

// A plot's volume: centre, half extents along the lot's two axes and up, and its rotation.
struct PlotVolume { float cx, cy, cz, h1, h2, hz, theta; };

PlotVolume VolumeFor(const HousingPlot &p)
{
	// The fork's guild plot volumes (the four "200" addresses of Sunrise Hills), measured on live there.
	if (IsGuildPlotDefinition(p.definition_id)) {
		struct Hall { const char *tag; PlotVolume v; };
		static const Hall halls[] = {
			{"Brimming",  {571.0f, -2228.0f, -0.7f, 175.5f, 350.0f, 350.0f, 87.9f * 3.14159265f / 180.0f}},
			{"Vanward",   {3031.5f, -755.2f, -0.4f, 175.5f, 350.0f, 350.0f, -3.5f * 3.14159265f / 180.0f}},
			{"Terminus",  {-1092.3f, 2427.8f, 114.6f, 175.5f, 350.0f, 350.0f, 0.7f * 3.14159265f / 180.0f}},
			{"Guild Way", {2694.4f, 2635.2f, 114.6f, 175.5f, 350.0f, 350.0f, -3.6f * 3.14159265f / 180.0f}},
		};
		for (const auto &h : halls) {
			if (p.address.find(h.tag) != std::string::npos) {
				return h.v;
			}
		}
	}
	float theta = 0.0f;
	auto  it    = g_plot_rot_rad.find(p.id);
	if (it != g_plot_rot_rad.end()) {
		theta = it->second;
	}
	const float half = static_cast<float>(RuleR(Housing, PlotHalfExtent));
	return {p.x, p.y, p.z, half, half, 350.0f, theta};
}

bool PointInVolume(const PlotVolume &v, float px, float py)
{
	const float dx = px - v.cx, dy = py - v.cy;
	const float si = std::sin(v.theta), co = std::cos(v.theta);
	return std::fabs(dx * si + dy * co) <= v.h1 && std::fabs(dx * co - dy * si) <= v.h2;
}

// ---------------------------------------------------------------------------------------------
// Upkeep. The record's upkeep cost-set id drives the client's Daily Cost / Time Left lines
// (Time Left = escrow / the set's amount), so that set's first entry is one day's cost.

bool ResolveUpkeepCost(const HousingPlot &p, HousingCost &out)
{
	const auto *d = FindDefinition(p.definition_id);
	if (!d || !d->UpkeepSetId()) {
		return false;
	}
	for (const auto &cost : d->costs) {
		if (cost.set_id == d->UpkeepSetId()) {
			out = cost;
			return true;
		}
	}
	return false;
}

uint64 DailyUpkeep(const HousingPlot &p)
{
	HousingCost up;
	if (!ResolveUpkeepCost(p, up) || up.charge_currency != 0) {
		return 0;
	}
	return up.charge_amount ? up.charge_amount : up.display_amount;
}

// The part of a plot's escrow that is still the purchase's starter escrow (audit housing-4). Purchase
// pays a week of upkeep into escrow out of the price, so that coin may only be spent on upkeep: it
// cannot be withdrawn, and a sale does not refund it. It is not stored: it is the starter (a week of
// upkeep, at most the dearest coin price of the definition, as purchase caps it at the price paid)
// less the upkeep billed since the purchase, and it is gone after a week. Where the buyer paid less
// than that, this over-reserves their own deposits for at most that week.
uint64 StarterEscrowLocked(const HousingPlot &p)
{
	if (!RuleB(Housing, StarterEscrowLocked) || RuleB(Housing, UpkeepFree) || p.owner_type == 0 ||
	    p.escrow_balance == 0) {
		return 0;
	}
	const uint64 daily = DailyUpkeep(p);
	const auto  *d     = FindDefinition(p.definition_id);
	if (!daily || !d || !d->PriceSetId()) {
		return 0;
	}
	uint64 dearest = 0;
	for (const auto &cost : d->costs) {
		if (cost.set_id == d->PriceSetId() && cost.charge_currency == 0) {
			dearest = std::max<uint64>(dearest, cost.charge_amount);
		}
	}
	const uint64 starter = std::min<uint64>(daily * 7, dearest);
	if (!starter) {
		return 0;
	}
	auto r = database.QueryDatabase(fmt::format(
		"SELECT GREATEST(0, TIMESTAMPDIFF(SECOND, `purchased_at`, NOW())) FROM `house_plot` "
		"WHERE `id` = {} AND `purchased_at` IS NOT NULL", p.id));
	if (!r.Success() || !r.RowCount()) {
		return 0;
	}
	const uint64 elapsed = ColU64(r.begin(), 0);
	if (elapsed >= 7ull * 86400) {
		return 0;
	}
	const uint64 billed = daily * elapsed / 86400;
	const uint64 locked = starter > billed ? starter - billed : 0;
	return std::min(locked, p.escrow_balance);
}

// Guild plots (audit housing-3): with Housing:GuildEscrowLeaderOnly, only the guild leader may take
// coin out of a guild plot's escrow (withdraw, or the refund on sale), so one officer holding the
// plot-sell permission cannot pocket what the members paid in.
bool MayTakeGuildEscrow(Client *c, const HousingPlot &p)
{
	return p.owner_type != 8 || !RuleB(Housing, GuildEscrowLeaderOnly) ||
	       (c->IsInAGuild() && c->GuildID() == p.owner_id && c->GuildRank() == GUILD_LEADER);
}

// Drains the escrow by the time since it was last reconciled; once it is empty `expired_since`
// is set, which the record sends as the Expired Time (the client then refuses adding items).
// `upkeep_paid_until` is the reconcile clock. The fork then evicts after a grace period by packing
// everything into parcels; eviction is not ported, so an expired plot just stays expired.
void ReconcileUpkeep(HousingPlot &p)
{
	if (p.owner_type == 0) {
		return;
	}
	if (RuleB(Housing, UpkeepFree)) {
		database.QueryDatabase(fmt::format(
			"UPDATE `house_plot` SET `expired_since` = NULL, `upkeep_paid_until` = NULL WHERE `id` = {} "
			"AND (`expired_since` IS NOT NULL OR `upkeep_paid_until` IS NOT NULL)", p.id));
		p.expired_at = 0;
		return;
	}
	// Opt Out suspends upkeep: an opted-out plot is not billed and cannot expire for non-payment.
	// The client only round-trips the flag; this is the server-side effect (see docs/unknowns.md).
	if (RuleB(Housing, OptOutSuspendsUpkeep) && p.opt_out) {
		database.QueryDatabase(fmt::format(
			"UPDATE `house_plot` SET `expired_since` = NULL, `upkeep_paid_until` = NULL WHERE `id` = {} "
			"AND (`expired_since` IS NOT NULL OR `upkeep_paid_until` IS NOT NULL)", p.id));
		p.expired_at = 0;
		return;
	}
	const uint64 daily = DailyUpkeep(p);
	if (daily == 0) {
		return;
	}
	// `expired_since` is assigned first, while the other two columns still hold their old values.
	database.QueryDatabase(fmt::format(
		"UPDATE `house_plot` SET "
		"`expired_since` = CASE WHEN GREATEST(0, CAST(`escrow_balance` AS SIGNED) - "
		"  FLOOR(GREATEST(0, TIMESTAMPDIFF(SECOND, COALESCE(`upkeep_paid_until`, NOW()), NOW())) * {0} / 86400)) = 0 "
		"  THEN COALESCE(`expired_since`, NOW()) ELSE NULL END, "
		"`escrow_balance` = GREATEST(0, CAST(`escrow_balance` AS SIGNED) - "
		"  FLOOR(GREATEST(0, TIMESTAMPDIFF(SECOND, COALESCE(`upkeep_paid_until`, NOW()), NOW())) * {0} / 86400)), "
		"`upkeep_paid_until` = NOW() "
		"WHERE `id` = {1} AND `owner_type` <> 0",
		daily, p.id));
	auto r = database.QueryDatabase(fmt::format(
		"SELECT `escrow_balance`, COALESCE(UNIX_TIMESTAMP(`expired_since`), 0) FROM `house_plot` WHERE `id` = {}", p.id));
	if (r.Success() && r.RowCount()) {
		p.escrow_balance = ColU64(r.begin(), 0);
		p.expired_at     = static_cast<uint32>(ColU64(r.begin(), 1));
	}
}

// ---------------------------------------------------------------------------------------------
// Records.

// One RealEstate record (RealEstate::Deserialize), the body of 0x6fd0 / 0x63fd. The client's docs:
// u32 id, f18, parent, definition, guild (-1 none), f28; str address; str owner; u32 f34; u32 child
// count; str name; u32 children[count]; u8 n x {u32 currency, f64 balance}; u32 upkeep set, f40; u8.
// The fork sent the first string empty (its ToB "handle") and the address only as the name; the
// address goes in both here, so either reading finds it. The record's parent is the neighborhood
// estate, as on live.
void PutRecord(std::vector<uint8> &b, const HousingPlot &p)
{
	const bool   upkeep_free = RuleB(Housing, UpkeepFree);
	const uint32 parent      = p.neighborhood_id ? kNeighborhoodEstateBase + p.neighborhood_id : 0;
	HousingCost  up;
	const uint32 upkeep_id   = (!upkeep_free && ResolveUpkeepCost(p, up)) ? up.id : 0;

	PutU32(b, p.id);
	PutU32(b, 0);
	PutU32(b, parent);
	PutU32(b, p.definition_id);
	PutU32(b, p.owner_type == 8 ? p.owner_id : 0xFFFFFFFFu);
	PutU32(b, 0);
	PutLStr(b, p.address);
	PutLStr(b, p.owner_name);
	PutU32(b, 0);
	PutU32(b, 0);              // no child estates
	PutLStr(b, p.address);
	PutU8(b, 1);               // one escrow entry: currency 0, the total in copper (the client splits it)
	PutU32(b, 0);
	PutDouble(b, static_cast<double>(p.escrow_balance));
	PutU32(b, upkeep_id);      // 0 matches no set: "Unlimited"
	PutU32(b, upkeep_free ? 0 : p.expired_at);
	PutU8(b, p.opt_out);
}

void SendRecord(Client *c, EmuOpcode op, const HousingPlot &p)
{
	std::vector<uint8> b;
	PutRecord(b, p);
	Queue(c, op, b);
}

// 0x2691 form B: one record, which opens the purchase window when the flags are set. The client
// takes the THIRD string as the address and the fourth as the owner; the fork put the address in
// the second. It goes in both.
void SendPlotSearchRecord(Client *c, const HousingPlot &p)
{
	std::vector<uint8> b;
	PutU32(b, 0);
	PutU8(b, p.owner_type == 8 ? 8 : 4);
	PutU32(b, 0);
	PutU16(b, 1);  // auto open
	PutU32(b, p.id);
	PutU32(b, p.neighborhood_id ? kNeighborhoodEstateBase + p.neighborhood_id : 0);
	PutU32(b, p.definition_id);
	PutU32(b, p.owner_type == 8 ? p.owner_id : 0xFFFFFFFFu);
	PutU32(b, 0);
	PutLStr(b, "");
	PutLStr(b, p.address);
	PutLStr(b, p.address);
	PutLStr(b, p.owner_name);
	for (int i = 0; i < 4; ++i) {
		PutU32(b, 0);
	}
	PutU8(b, 1);
	Queue(c, OP_RealEstateSearch, b);
}

void SendNeighborhoodEstate(Client *c)
{
	const uint32 hood = CurrentNeighborhoodId();
	if (!hood) {
		return;
	}
	HousingPlot estate;
	estate.id            = kNeighborhoodEstateBase + hood;
	estate.definition_id = kNeighborhoodDefinitionId;
	estate.address       = NeighborhoodName(hood).empty() ? "Neighborhood" : NeighborhoodName(hood);
	auto r = database.QueryDatabase(fmt::format(
		"SELECT `owner_type`, `owner_id` FROM `house_neighborhood` WHERE `id` = {}", hood));
	if (r.Success() && r.RowCount() && ColU32(r.begin(), 0) == 8) {
		estate.owner_type = 8;
		estate.owner_id   = ColU32(r.begin(), 1);
	}
	SendRecord(c, OP_RealEstateSetCurrent, estate);
}

// 0x49df: every plot volume of the zone. Each area is the unit cube [-1, 1]^3 under a row-major
// local -> world matrix whose translation row is in the client's order (server y, x, z).
void SendAreaList(Client *c)
{
	const auto &plots = ZonePlots();
	if (plots.empty()) {
		return;
	}
	std::vector<uint8> b;
	PutU32(b, static_cast<uint32>(plots.size()));
	for (const auto &p : plots) {
		PutU32(b, p.id);
		const PlotVolume v  = VolumeFor(p);
		const float      si = std::sin(v.theta), co = std::cos(v.theta);
		const float m[16] = {
			v.h1 * co,  v.h1 * si, 0.0f, 0.0f,
			-v.h2 * si, v.h2 * co, 0.0f, 0.0f,
			0.0f,       0.0f,      v.hz, 0.0f,
			v.cy,       v.cx,      v.cz, 1.0f,
		};
		for (float f : m) {
			PutFloat(b, f);
		}
		PutU32(b, 0);
		PutU32(b, 0);
		PutU32(b, 0);
		PutU32(b, p.id);           // the fork's guess: the estate the area belongs to
		PutU32(b, 0xFFFFFFFFu);
	}
	Queue(c, OP_RealEstateAreaList, b);
}

// ---------------------------------------------------------------------------------------------
// Access.

// Live's default grants per group: 0 Everyone, 1 Visitor, 2 Acquaintance, 3 Friend, 4 Trustee,
// 5 Co-Owner, 6 reserved.
const uint32 kDefaultGroupGrant[7] = {0x0003, 0x0003, 0x0803, 0x0E03, 0x1F87, 0x1FFF, 0x0000};

void LoadGroupMasks(uint32 plot_id, uint32 out[7])
{
	for (int g = 0; g < 7; ++g) {
		out[g] = kDefaultGroupGrant[g];
	}
	auto r = database.QueryDatabase(fmt::format(
		"SELECT `group_index`, `granted` FROM `house_group_access` WHERE `real_estate_id` = {}", plot_id));
	for (auto row = r.begin(); r.Success() && row != r.end(); ++row) {
		const uint32 g = ColU32(row, 0);
		if (g <= 6) {
			out[g] = ColU32(row, 1);
		}
	}
}

bool IsOwner(Client *c, const HousingPlot &p)
{
	return (p.owner_type == 4 && p.owner_id == c->CharacterID()) ||
	       (p.owner_type == 8 && c->IsInAGuild() && c->GuildID() == p.owner_id &&
	        guild_mgr.CheckPermission(c->GuildID(), c->GuildRank(), GUILD_ACTION_REAL_ESTATE_GUILD_PLOT_SELL));
}

uint32 EffectiveGrant(Client *c, const HousingPlot &p)
{
	if (IsOwner(c, p)) {
		return Housing::HousePerm_All;
	}
	uint32 masks[7];
	LoadGroupMasks(p.id, masks);
	uint32 grant   = 0;
	bool   matched = false;

	auto r = database.QueryDatabase(fmt::format(
		"SELECT `group_index` FROM `house_access` WHERE `real_estate_id` = {} AND `character_id` = {} LIMIT 1",
		p.id, c->CharacterID()));
	if (r.Success() && r.RowCount()) {
		const uint32 g = ColU32(r.begin(), 0);
		grant |= masks[g <= 6 ? g : 0];
		matched = true;
	}

	// A guildmate gets the group the Owner's Clubs give their rank ("_Guild<rank>").
	uint32 owner_guild = 0;
	if (p.owner_type == 8) {
		owner_guild = p.owner_id;
	} else if (p.owner_type == 4) {
		owner_guild = database.GetGuildIDByCharID(p.owner_id);
	}
	if (owner_guild && owner_guild != GUILD_NONE && c->GuildID() == owner_guild) {
		auto cr = database.QueryDatabase(fmt::format(
			"SELECT `group_index` FROM `house_club_access` WHERE `real_estate_id` = {} AND `club_token` = '_Guild{}' LIMIT 1",
			p.id, static_cast<uint32>(c->GuildRank())));
		if (cr.Success() && cr.RowCount()) {
			const uint32 g = ColU32(cr.begin(), 0);
			grant |= masks[g <= 6 ? g : 0];
			matched = true;
		}
	}
	// A member of a player owner's fellowship gets the group the Owner's Clubs give "_Fellowship". The
	// client may send the token without its underscore, so both are read (the fork's reading).
	if (p.owner_type == 4 && p.owner_id && Fellowships::ShareFellowship(p.owner_id, c->CharacterID())) {
		auto fr = database.QueryDatabase(fmt::format(
			"SELECT `group_index` FROM `house_club_access` WHERE `real_estate_id` = {} "
			"AND `club_token` IN ('_Fellowship', 'Fellowship') LIMIT 1", p.id));
		if (fr.Success() && fr.RowCount()) {
			const uint32 g = ColU32(fr.begin(), 0);
			grant |= masks[g <= 6 ? g : 0];
			matched = true;
		}
	}
	if (matched) {
		return grant;
	}
	// Passers-by get the Everyone group (audit housing-5: an owner who takes Enter away from Everyone
	// closes the lot to strangers). Its default grant is Enter | ReceiveBuffs, the old fixed floor.
	return masks[0];
}

// 0x485d: u32 re; 7 x {u32 group, u32 bits}; u32 n x {str name, u32 group}.
void SendAccessTable(Client *c, uint32 plot_id)
{
	uint32 masks[7];
	LoadGroupMasks(plot_id, masks);
	std::vector<uint8> b;
	PutU32(b, plot_id);
	for (uint32 g = 0; g < 7; ++g) {
		PutU32(b, g);
		PutU32(b, masks[g]);
	}
	std::vector<std::pair<std::string, uint32>> names;
	auto r = database.QueryDatabase(fmt::format(
		"SELECT `character_name`, `group_index` FROM `house_access` WHERE `real_estate_id` = {} ORDER BY `id`", plot_id));
	for (auto row = r.begin(); r.Success() && row != r.end(); ++row) {
		names.emplace_back(Col(row, 0), ColU32(row, 1));
	}
	auto cr = database.QueryDatabase(fmt::format(
		"SELECT `club_token`, `group_index` FROM `house_club_access` WHERE `real_estate_id` = {} ORDER BY `id`", plot_id));
	for (auto row = cr.begin(); cr.Success() && row != cr.end(); ++row) {
		names.emplace_back(Col(row, 0), ColU32(row, 1));
	}
	PutU32(b, static_cast<uint32>(names.size()));
	for (const auto &n : names) {
		PutLStr(b, n.first);
		PutU32(b, n.second);
	}
	Queue(c, OP_RealEstateAccess, b);
}

// ---------------------------------------------------------------------------------------------
// Objects: placed furniture and the yard's storage.

struct StoredObject {
	uint32      id{};
	uint32      plot_id{};
	uint32      item_id{};
	int32       charges{1};
	std::string actor_tag;
	float       x{}, y{}, z{}, heading{}, pitch{}, roll{}, scale{1.0f}; // x, y, z in the client's order
	uint32      augs[6]{};
	uint32      placed_by{};
	uint32      color{};
	uint8       attuned{};
	std::string custom_data;
	uint32      ornament_icon{};
	uint32      ornament_idfile{};
	int32       ornament_hero_model{};
	uint8       stored_in{}; // 0 placed, 3 the shed (2 closet and 6 crate are child estates: not ported)
	uint8       is_npc{};    // a housing NPC item: placed, it is a spawn (house_npc_item)
};

const char *kObjectColumns =
	"`id`,`real_estate_id`,`item_id`,`charges`,`actor_tag`,`x`,`y`,`z`,`heading`,`pitch`,`roll`,`scale`,"
	"`aug_1`,`aug_2`,`aug_3`,`aug_4`,`aug_5`,`aug_6`,`placed_by`,`color`,`attuned`,`custom_data`,"
	"`ornament_icon`,`ornament_idfile`,`ornament_hero_model`,`stored_in`,`is_npc`";

void ParseObject(MySQLRequestRow row, StoredObject &s)
{
	s.id        = ColU32(row, 0);
	s.plot_id   = ColU32(row, 1);
	s.item_id   = ColU32(row, 2);
	s.charges   = Strings::ToInt(Col(row, 3), 1);
	s.actor_tag = Col(row, 4);
	s.x         = ColF(row, 5);
	s.y         = ColF(row, 6);
	s.z         = ColF(row, 7);
	s.heading   = ColF(row, 8);
	s.pitch     = ColF(row, 9);
	s.roll      = ColF(row, 10);
	s.scale     = ColF(row, 11);
	for (int i = 0; i < 6; ++i) {
		s.augs[i] = ColU32(row, 12 + i);
	}
	s.placed_by           = ColU32(row, 18);
	s.color               = ColU32(row, 19);
	s.attuned             = static_cast<uint8>(ColU32(row, 20));
	s.custom_data         = Col(row, 21);
	s.ornament_icon       = ColU32(row, 22);
	s.ornament_idfile     = ColU32(row, 23);
	s.ornament_hero_model = Strings::ToInt(Col(row, 24));
	s.stored_in           = static_cast<uint8>(ColU32(row, 25));
	s.is_npc              = static_cast<uint8>(ColU32(row, 26));
}

std::vector<StoredObject> LoadPlotObjects(uint32 plot_id)
{
	std::vector<StoredObject> out;
	auto r = database.QueryDatabase(fmt::format(
		"SELECT {} FROM `house_object` WHERE `real_estate_id` = {} ORDER BY `id`", kObjectColumns, plot_id));
	for (auto row = r.begin(); r.Success() && row != r.end(); ++row) {
		StoredObject s;
		ParseObject(row, s);
		out.push_back(std::move(s));
	}
	return out;
}

bool LoadObject(uint32 object_id, uint32 plot_id, StoredObject &s)
{
	auto r = database.QueryDatabase(fmt::format(
		"SELECT {} FROM `house_object` WHERE `id` = {} AND `real_estate_id` = {} LIMIT 1",
		kObjectColumns, object_id, plot_id));
	if (!r.Success() || !r.RowCount()) {
		return false;
	}
	ParseObject(r.begin(), s);
	return true;
}

bool InsertObject(const StoredObject &s)
{
	auto r = database.QueryDatabase(fmt::format(
		"INSERT INTO `house_object` (`id`,`real_estate_id`,`item_id`,`charges`,`actor_tag`,`x`,`y`,`z`,"
		"`heading`,`pitch`,`roll`,`scale`,`aug_1`,`aug_2`,`aug_3`,`aug_4`,`aug_5`,`aug_6`,`placed_by`,"
		"`color`,`attuned`,`custom_data`,`ornament_icon`,`ornament_idfile`,`ornament_hero_model`,`stored_in`,`is_npc`) "
		"VALUES ({},{},{},{},'{}',{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},{},'{}',{},{},{},{},{})",
		s.id, s.plot_id, s.item_id, s.charges, Strings::Escape(s.actor_tag), s.x, s.y, s.z, s.heading, s.pitch,
		s.roll, s.scale, s.augs[0], s.augs[1], s.augs[2], s.augs[3], s.augs[4], s.augs[5], s.placed_by, s.color,
		s.attuned, Strings::Escape(s.custom_data), s.ornament_icon, s.ornament_idfile, s.ornament_hero_model,
		s.stored_in, s.is_npc));
	if (!r.Success()) {
		LogError("Housing: could not store object [{}] on plot [{}]: {}", s.id, s.plot_id, r.ErrorMessage());
	}
	return r.Success();
}

// Row ids come from one sequence so a pending placement can name its row before it exists.
uint32 NextObjectId()
{
	auto r = database.QueryDatabase("INSERT INTO `house_id_seq` () VALUES ()");
	if (!r.Success() || r.LastInsertedID() == 0 || r.LastInsertedID() > 0x7FFFFFFEu) {
		LogError("Housing: house_id_seq allocation failed: {}", r.ErrorMessage());
		return 0;
	}
	const uint32 id = r.LastInsertedID();
	database.QueryDatabase(fmt::format("DELETE FROM `house_id_seq` WHERE `id` < {}", id));
	return id;
}

void CaptureItemState(const EQ::ItemInstance *inst, StoredObject &s)
{
	s.item_id = inst->GetID();
	s.charges = inst->GetCharges();
	for (uint8 a = 0; a < 6; ++a) {
		s.augs[a] = inst->GetAugmentItemID(a);
	}
	s.color               = inst->GetColor();
	s.attuned             = inst->IsAttuned() ? 1 : 0;
	s.custom_data         = inst->GetCustomDataString();
	s.ornament_icon       = inst->GetOrnamentationIcon();
	s.ornament_idfile     = inst->GetOrnamentationIDFile();
	s.ornament_hero_model = static_cast<int32>(inst->GetOrnamentHeroModel());
}

// The row as an item. For the items window its serial number is the row id, so the client's
// requests about a stored row carry the row's key; given back to a player it keeps the fresh serial
// CreateItem handed out.
EQ::ItemInstance *BuildRowItem(const StoredObject &s, bool row_serial = true)
{
	EQ::ItemInstance *inst = database.CreateItem(
		s.item_id, static_cast<int16>(s.charges), s.augs[0], s.augs[1], s.augs[2], s.augs[3], s.augs[4], s.augs[5],
		s.attuned != 0, s.custom_data, s.ornament_icon, s.ornament_idfile, static_cast<uint32>(s.ornament_hero_model));
	if (!inst) {
		return nullptr;
	}
	inst->SetColor(s.color);
	if (row_serial) {
		inst->SetSerialNumber(static_cast<int32>(s.id));
	}
	return inst;
}

// The placed look: the item's own model, or its ornament's ("IT" + digits only).
std::string ActorTagFor(const EQ::ItemData *item, uint32 ornament_idfile)
{
	if (!item) {
		return "";
	}
	std::string tag = item->IDFile;
	if (ornament_idfile && tag.size() >= 3 && (tag[0] == 'I' || tag[0] == 'i') && (tag[1] == 'T' || tag[1] == 't') &&
	    tag[2] >= '0' && tag[2] <= '9') {
		tag = fmt::format("IT{}", ornament_idfile);
	}
	return tag;
}

struct PlacedObject {
	std::string actor_tag, key;
	uint32      real_estate_id{}, object_id{}, item_id{};
	float       scale{1.0f}, heading{}, pitch{}, roll{}, x{}, y{}, z{};
	bool        unassigned{};  // a place reply: the ids go out as -1 (not yet in any estate)
	bool        native_move{}; // a place reply moving an object the client already holds
	bool        npc{};         // a housing NPC item (the record's NpcItem byte)
};

PlacedObject ObjectFromRow(const StoredObject &s)
{
	PlacedObject o;
	o.actor_tag      = s.actor_tag;
	o.key            = ObjectKey(s.id);
	o.real_estate_id = s.plot_id;
	o.object_id      = s.id;
	o.item_id        = s.item_id;
	o.scale          = s.scale;
	o.heading        = s.heading;
	o.pitch          = s.pitch;
	o.roll           = s.roll;
	o.x              = s.x;
	o.y              = s.y;
	o.z              = s.z;
	o.npc            = s.is_npc != 0;
	return o;
}

// EQPlacedItem (0x1045, and the object part of the 0x626e reply): cstr tag, u8 NPC item, u32, u32,
// cstr key, u32 re, u32 item, f32 scale, heading, pitch, roll, x, y, z (the actor's order: server
// y, x, z), u8 no collision, u8 wall only, u8 no free mode, u32 wall allowed, 7 x u32 (scale min,
// max, default, heading, pitch, roll, light). The fork sends the item id in the first u32, which the
// Hailstone client's docs call an NPC item's creature scale; this is not an NPC item.
// Scale limits are the fork's defaults (0.1 .. 2.5); its per-item limits come from item columns
// stock does not load.
std::vector<uint8> PlacedObjectBody(const PlacedObject &o)
{
	std::vector<uint8> b;
	PutCString(b, o.actor_tag, 63);
	PutU8(b, o.npc ? 1 : 0);
	PutU32(b, o.item_id);
	PutU32(b, 0xFFFFFFFFu);
	PutCString(b, o.key, 63);
	PutU32(b, o.unassigned ? 0xFFFFFFFFu : o.real_estate_id);
	PutU32(b, o.unassigned ? 0xFFFFFFFFu : o.object_id);
	PutFloat(b, o.scale);
	PutFloat(b, o.heading);
	PutFloat(b, o.pitch);
	PutFloat(b, o.roll);
	PutFloat(b, o.x);
	PutFloat(b, o.y);
	PutFloat(b, o.z);
	PutU8(b, o.npc ? 1 : 0); // no collision: the client forces it for an NPC item (H 43.154)
	PutU8(b, 0);
	PutU8(b, 0);
	PutU32(b, 0);       // floor only
	PutFloat(b, 0.1f);
	PutFloat(b, 2.5f);
	PutFloat(b, 1.0f);
	PutFloat(b, 0.0f);
	PutFloat(b, 0.0f);
	PutFloat(b, 0.0f);
	PutU32(b, 0);
	return b;
}

void SendPlacedObject(Client *c, const PlacedObject &o)
{
	Queue(c, OP_RealEstatePlaceObject, PlacedObjectBody(o));
}

void BroadcastPlacedObject(const PlacedObject &o)
{
	QueueAll(OP_RealEstatePlaceObject, PlacedObjectBody(o));
}

// ---------------------------------------------------------------------------------------------
// Housing NPC items. A placeable item listed in `house_npc_item` is, once placed, an ordinary NPC
// spawn of that npc_types row: the record goes out with the NpcItem byte set, and 0x21ea ties the
// spawn to the record (client game_connection_real_estate.cpp:251; RoF2 H 43.77, N 48.1: a creature
// cannot render as a placed object, it is a spawn the record points at). The table ships empty.

thread_local std::map<uint32, uint32> g_npc_items;        // item id -> npc_types id
thread_local bool                     g_npc_items_loaded = false;
thread_local std::map<uint32, uint16> g_npc_spawns;       // house_object id -> entity id

uint32 NpcTypeForItem(uint32 item_id)
{
	if (!g_npc_items_loaded) {
		g_npc_items_loaded = true;
		g_npc_items.clear();
		auto r = database.QueryDatabase("SELECT `item_id`, `npc_type_id` FROM `house_npc_item`");
		for (auto row = r.begin(); r.Success() && row != r.end(); ++row) {
			g_npc_items[ColU32(row, 0)] = ColU32(row, 1);
		}
	}
	auto it = g_npc_items.find(item_id);
	return it == g_npc_items.end() ? 0 : it->second;
}

NPC *NpcForObject(uint32 object_id)
{
	auto it = g_npc_spawns.find(object_id);
	if (it == g_npc_spawns.end()) {
		return nullptr;
	}
	Mob *m = entity_list.GetMob(it->second);
	if (!m || !m->IsNPC()) {
		g_npc_spawns.erase(it);
		return nullptr;
	}
	return m->CastToNPC();
}

// The row's NPC, spawned where the row stands (x, y are in the client's order: server y, x).
NPC *EnsureNpc(const StoredObject &s)
{
	if (!s.is_npc || s.stored_in != 0 || !zone) {
		return nullptr;
	}
	if (NPC *n = NpcForObject(s.id)) {
		return n;
	}
	const uint32 npc_type_id = NpcTypeForItem(s.item_id);
	const NPCType *t = npc_type_id ? content_db.LoadNPCTypesData(npc_type_id) : nullptr;
	if (!t) {
		LogError("Housing: object [{}] (item [{}]) is an NPC item without a valid npc_types row [{}]", s.id, s.item_id,
			npc_type_id);
		return nullptr;
	}
	auto npc = new NPC(t, nullptr, glm::vec4(s.y, s.x, s.z, s.heading), GravityBehavior::Water);
	entity_list.AddNPC(npc, true, true);
	g_npc_spawns[s.id] = npc->GetID();
	return npc;
}

void DespawnNpc(uint32 object_id)
{
	if (NPC *n = NpcForObject(object_id)) {
		n->Depop(false);
	}
	g_npc_spawns.erase(object_id);
}

// 0x21ea (32 bytes, client real_estate_packets.cpp:657): u32 spawn id, the 16-digit key at +4,
// u32 estate at +0x18, u32 object at +0x1c.
std::vector<uint8> NpcItemBody(uint32 spawn_id, uint32 plot_id, uint32 object_id)
{
	std::vector<uint8> b(0x20, 0);
	const std::string key = ObjectKey(object_id);
	memcpy(&b[0x00], &spawn_id, sizeof(uint32));
	memcpy(&b[0x04], key.c_str(), std::min<size_t>(key.size(), 16));
	memcpy(&b[0x18], &plot_id, sizeof(uint32));
	memcpy(&b[0x1c], &object_id, sizeof(uint32));
	return b;
}

// 0x21ea for the row's spawn (to one client, or every client of the zone), before its record.
void SendNpcItem(Client *c, const StoredObject &s)
{
	NPC *n = EnsureNpc(s);
	if (!n) {
		return;
	}
	const auto body = NpcItemBody(n->GetID(), s.plot_id, s.id);
	if (c) {
		Queue(c, OP_RealEstateNpcItem, body);
	} else {
		QueueAll(OP_RealEstateNpcItem, body);
	}
}

// 0x2a9e: at least 0x28 bytes, the estate at +0x20 and the object at +0x24.
void BroadcastRemoveObject(uint32 plot_id, uint32 object_id)
{
	DespawnNpc(object_id);
	std::vector<uint8> b(0x28, 0);
	memcpy(&b[0x20], &plot_id, sizeof(uint32));
	memcpy(&b[0x24], &object_id, sizeof(uint32));
	QueueAll(OP_RealEstateRemoveObject, b);
}

// 0x626e reply: the object (ids -1), then the session: a 7-byte item index, 3 x u8, 3 x u32 and
// the code map, u32 n then n + 1 x {u32 area, u32 code}; code 0 on the plot's area allows it.
void SendPlaceReply(Client *c, const PlacedObject &o, uint32 plot_id)
{
	auto b = PlacedObjectBody(o);
	PutU8(b, 0);
	PutU16(b, 0);
	PutU16(b, 0);
	PutU16(b, 0);
	PutU8(b, 1);
	PutU8(b, o.native_move ? 1 : 0);
	PutU8(b, 0);
	PutU32(b, 0);
	PutU32(b, 0);
	PutU32(b, 0);
	PutU32(b, 0);
	PutU32(b, plot_id);
	PutU32(b, 0);
	Queue(c, OP_RealEstatePlaceRequest, b);
}

// ---------------------------------------------------------------------------------------------
// The items window feed (0x087f, encoded in rof2.cpp because the rows carry serialized items).

thread_local std::map<uint32, std::set<uint32>> g_feeds_sent; // character id -> plots fed this zone session

void SendForgetSummary(Client *c, uint32 plot_id)
{
	std::vector<uint8> b;
	PutU32(b, plot_id);
	Queue(c, OP_RealEstateForgetSummary, b);
}

void SendContentFeed(Client *c, const HousingPlot &plot)
{
	if (!c->Connected()) {
		return; // the encoder must run now: the rows point at item instances freed below
	}
	const auto objects = LoadPlotObjects(plot.id);
	std::vector<std::unique_ptr<EQ::ItemInstance>> insts;
	std::vector<const StoredObject *>              rows;
	for (const auto &s : objects) {
		EQ::ItemInstance *inst = BuildRowItem(s);
		if (!inst) {
			LogError("Housing: object [{}] item [{}] could not be rebuilt for the items window", s.id, s.item_id);
			continue;
		}
		insts.emplace_back(inst);
		rows.push_back(&s);
	}

	const uint32 len = static_cast<uint32>(sizeof(RealEstateContent_Struct) +
	                                       rows.size() * sizeof(RealEstateContentItem_Struct));
	auto  out  = new EQApplicationPacket(OP_RealEstateContent, len);
	auto *head = reinterpret_cast<RealEstateContent_Struct *>(out->pBuffer);
	head->real_estate_id = plot.id;
	strn0cpy(head->name, plot.address.c_str(), sizeof(head->name));
	head->item_count = static_cast<uint32>(rows.size());
	auto *items = reinterpret_cast<RealEstateContentItem_Struct *>(out->pBuffer + sizeof(RealEstateContent_Struct));
	std::map<uint32, std::string> names;
	for (size_t i = 0; i < rows.size(); ++i) {
		const auto &s   = *rows[i];
		auto       &row = items[i];
		row.real_estate_id      = plot.id;
		row.real_estate_item_id = s.id;
		row.placed              = s.stored_in == 0 ? 1 : 0;
		auto it = names.find(s.placed_by);
		if (it == names.end()) {
			it = names.emplace(s.placed_by, database.GetCharNameByID(s.placed_by)).first;
		}
		strn0cpy(row.owner, it->second.c_str(), sizeof(row.owner));
		if (insts[i]->GetItem()) {
			strn0cpy(row.name2, insts[i]->GetItem()->Name, sizeof(row.name2));
		}
		row.slot_id = -1;
		row.inst    = insts[i].get();
	}
	c->QueuePacket(out);
	safe_delete(out);
	g_feeds_sent[c->CharacterID()].insert(plot.id);
	LogInfo("Housing: items window feed for [{}]: plot [{}], [{}] row(s)", c->GetName(), plot.id, rows.size());
}

// After a change: drop the client's rows for the plot and feed them again.
void RefreshContent(Client *c, uint32 plot_id)
{
	HousingPlot plot;
	if (!LoadPlotById(plot_id, plot)) {
		return;
	}
	SendForgetSummary(c, plot_id);
	SendContentFeed(c, plot);
}

// ---------------------------------------------------------------------------------------------
// Placement sessions, one per character: 0x626e opens one, 0x711a commits it.

struct PendingPlacement {
	std::string key;
	uint32      object_id{};   // the row it becomes (new) or is (move)
	uint32      plot_id{};
	bool        is_move{};
	int32       item_serial{}; // new: the inventory item's serial
	uint32      item_id{};
	std::string actor_tag;
};
thread_local std::map<uint32, PendingPlacement> g_pending;

// An item in the player's possessions (and their bags) by the serial the client echoes.
const EQ::ItemInstance *FindBySerial(Client *c, int32 serial, int16 &slot_out)
{
	if (serial <= 0) {
		return nullptr;
	}
	for (int16 i = EQ::invslot::POSSESSIONS_BEGIN; i <= EQ::invslot::POSSESSIONS_END; ++i) {
		const EQ::ItemInstance *inst = c->GetInv().GetItem(i);
		if (!inst) {
			continue;
		}
		if (inst->GetSerialNumber() == serial) {
			slot_out = i;
			return inst;
		}
		if (!inst->IsClassBag()) {
			continue;
		}
		for (uint8 b = EQ::invbag::SLOT_BEGIN; b <= EQ::invbag::SLOT_END; ++b) {
			const EQ::ItemInstance *sub = inst->GetItem(b);
			if (sub && sub->GetSerialNumber() == serial) {
				slot_out = EQ::InventoryProfile::CalcSlotId(i, b);
				return sub;
			}
		}
	}
	return nullptr;
}

// Takes the placed or stored copy out of the inventory: one of a stack, or all of it.
void ConsumeItem(Client *c, const EQ::ItemInstance *inst, int16 slot, bool one_of_stack)
{
	if (one_of_stack && slot == EQ::invslot::slotCursor) {
		// A quantity delete on the cursor does not leave the rest behind, so the rest goes back on.
		std::unique_ptr<EQ::ItemInstance> rest(inst->Clone());
		const int32 remainder = inst->GetCharges() - 1;
		c->DeleteItemInInventory(EQ::invslot::slotCursor, 0, true);
		if (remainder > 0 && rest) {
			rest->SetCharges(static_cast<int16>(remainder));
			c->PushItemOnCursor(*rest, true);
		}
		return;
	}
	c->DeleteItemInInventory(slot, one_of_stack ? 1 : 0, true);
}

bool GiveBack(Client *c, const StoredObject &s, const char *&where)
{
	std::unique_ptr<EQ::ItemInstance> give(BuildRowItem(s, false));
	if (!give) {
		return false;
	}
	if (c->PutItemInInventoryWithStacking(give.get())) {
		where = "inventory";
		return true;
	}
	if (c->PushItemOnCursor(*give, true)) {
		where = "cursor";
		return true;
	}
	return false;
}

// The plot the player stands on, for requests about it.
// 0x2aa7: the character's owned-estate list A, replaced: u32 n, n x u32 real estate id
// (hailstone-client src/net/real_estate_packets.h:203-205, src/net/game_connection_real_estate.cpp:229-240).
// Its own plots only (owner type 4); guild plots are not put in it.
void SendOwnedEstates(Client *c)
{
	std::vector<uint32> ids;
	auto r = database.QueryDatabase(fmt::format(
		"SELECT `id` FROM `house_plot` WHERE `owner_type` = 4 AND `owner_id` = {} ORDER BY `id`", c->CharacterID()));
	for (auto row = r.begin(); r.Success() && row != r.end(); ++row) {
		ids.push_back(ColU32(row, 0));
	}
	std::vector<uint8> b;
	PutU32(b, static_cast<uint32>(ids.size()));
	for (auto id : ids) {
		PutU32(b, id);
	}
	Queue(c, OP_RealEstateOwnedList, b);
}

// 0x76c6: one id added to (byte +0x68 = 1) or removed from (0) owned-estate list A. The client reads the id
// at +0 and the byte at +0x68 only, and wants at least 0x69 bytes (hailstone-client
// src/net/real_estate_packets.cpp:371-374, src/net/game_connection_real_estate.cpp:242-250;
// rof2decomp RealEstateManagerClient_HandleMessage); the rest is sent as zeros, 0x6c bytes in all.
void SendOwnedEstateToggle(Client *c, uint32 plot_id, bool add)
{
	std::vector<uint8> b(0x6c, 0);
	memcpy(b.data(), &plot_id, sizeof(plot_id));
	b[0x68] = add ? 1 : 0;
	Queue(c, OP_RealEstateOwnedToggle, b);
}

bool StandingPlot(Client *c, HousingPlot &plot)
{
	return c->GetHousingPlotId() && LoadPlotById(c->GetHousingPlotId(), plot);
}

void DropPending(Client *c)
{
	g_pending.erase(c->CharacterID());
}

// Every placed object of the plot into the shed, each with its 0x2a9e (and its NPC despawned).
uint32 StowAllPlaced(const HousingPlot &plot)
{
	uint32 stowed = 0;
	for (const auto &s : LoadPlotObjects(plot.id)) {
		if (s.stored_in != 0) {
			continue;
		}
		auto up = database.QueryDatabase(fmt::format(
			"UPDATE `house_object` SET `stored_in` = 3 WHERE `id` = {} AND `real_estate_id` = {} AND `stored_in` = 0",
			s.id, plot.id));
		if (up.Success() && up.RowsAffected()) {
			BroadcastRemoveObject(plot.id, s.id);
			++stowed;
		}
	}
	return stowed;
}

} // namespace

// =============================================================================================

bool Housing::Enabled(Client *c)
{
	return c && RuleB(Housing, EnableHousing);
}

void Housing::InvalidateCaches()
{
	g_npc_items_loaded = false;
	g_zone_plots_loaded = false;
	g_zone_plots.clear();
	g_catalog_loaded = false;
}

void Housing::OnZoneIn(Client *c)
{
	if (!Enabled(c) || !zone) {
		return;
	}
	DropPending(c);
	g_feeds_sent.erase(c->CharacterID());
	g_occupancy.erase(c->CharacterID());
	c->SetHousingPlotId(0);

	SendCatalog(c);
	SendOwnedEstates(c);
	if (!CurrentNeighborhoodId()) {
		return;
	}
	SendAreaList(c);

	// Every placed object of the zone's plots, read fresh (ownership may have changed elsewhere).
	int sent = 0;
	std::string cols;
	for (const auto &col : Strings::Split(kObjectColumns, ',')) {
		cols += (cols.empty() ? "o." : ",o.") + col;
	}
	auto r = database.QueryDatabase(fmt::format(
		"SELECT {} FROM `house_object` o JOIN `house_plot` p ON p.`id` = o.`real_estate_id` "
		"WHERE p.`zone` = '{}' AND p.`neighborhood_id` = {} AND o.`stored_in` = 0 ORDER BY o.`id`",
		cols, Strings::Escape(zone->GetShortName()), CurrentNeighborhoodId()));
	for (auto row = r.begin(); r.Success() && row != r.end(); ++row) {
		StoredObject s;
		ParseObject(row, s);
		if (s.is_npc) {
			SendNpcItem(c, s); // spawns it on the zone's first visit
		}
		SendPlacedObject(c, ObjectFromRow(s));
		++sent;
	}
	SendNeighborhoodEstate(c);
	LogInfo("Housing: zone-in volley for [{}]: catalog, [{}] area(s), [{}] placed object(s), neighborhood [{}]",
		c->GetName(), ZonePlots().size(), sent, CurrentNeighborhoodId());
}

void Housing::UpdateOccupancy(Client *c)
{
	if (!Enabled(c) || !zone || !c->Connected()) {
		return;
	}
	const auto &plots = ZonePlots();
	if (plots.empty()) {
		return;
	}
	const float px = c->GetX(), py = c->GetY();

	// Inside a lot's volume wins; otherwise the nearest lot within Housing:PlotRadius.
	const float        radius  = static_cast<float>(RuleR(Housing, PlotRadius));
	const HousingPlot *nearest = nullptr;
	float              best    = radius * radius;
	bool               inside  = false;
	for (const auto &p : plots) {
		const PlotVolume v  = VolumeFor(p);
		const float      dx = v.cx - px, dy = v.cy - py, d2 = dx * dx + dy * dy;
		if (PointInVolume(v, px, py)) {
			if (!inside || d2 < best) {
				best    = d2;
				nearest = &p;
				inside  = true;
			}
			continue;
		}
		if (!inside && d2 <= best) {
			best    = d2;
			nearest = &p;
		}
	}

	const uint32 now_on  = nearest ? nearest->id : 0;
	Occupancy   &occ     = g_occupancy[c->CharacterID()];
	const bool   changed = now_on != c->GetHousingPlotId() || occ.plot_id != now_on;
	const bool   entered = inside && !occ.inside;
	occ.plot_id          = now_on;
	occ.inside           = inside;

	if (changed) {
		c->SetHousingPlotId(now_on);
		LogInfo("Housing: [{}] now on plot [{}] ({})", c->GetName(), now_on, inside ? "inside its area" : "within the radius");
		if (!nearest) {
			occ.may_enter = true;
			SendNeighborhoodEstate(c);
			return;
		}
	} else if (!entered) {
		return;
	}

	HousingPlot plot;
	if (!LoadPlotById(now_on, plot)) {
		return;
	}
	const bool was_refused = !changed && !occ.may_enter;
	occ.may_enter          = (EffectiveGrant(c, plot) & HousePerm_Enter) != 0;

	// Entry is refused only inside the lot's own volume (audit housing-5): near it, the player is
	// on the street and only kept out of the plot's windows. A refused player is set down just
	// outside the lot's nearest edge, not sent to bind.
	if (!occ.may_enter) {
		if (inside) {
			const PlotVolume v  = VolumeFor(plot);
			const float      si = std::sin(v.theta), co = std::cos(v.theta);
			const float      dx = px - v.cx, dy = py - v.cy;
			float            u  = dx * si + dy * co; // PointInVolume's axes: |u| <= h1, |w| <= h2
			float            w  = dx * co - dy * si;
			constexpr float  kMargin = 5.0f;
			if (v.h1 - std::fabs(u) <= v.h2 - std::fabs(w)) {
				u = (u < 0.0f ? -1.0f : 1.0f) * (v.h1 + kMargin);
			} else {
				w = (w < 0.0f ? -1.0f : 1.0f) * (v.h2 + kMargin);
			}
			c->Message(Chat::Red, "You do not have permission to enter this property.");
			c->MovePC(v.cx + u * si + w * co, v.cy + u * co - w * si, c->GetZ(), c->GetHeading());
			occ.inside = false;
		}
		if (changed) {
			SendNeighborhoodEstate(c);
		}
		return;
	}
	if (!changed && !was_refused) {
		return; // stepped inside a lot they were already near and may enter: nothing new to send
	}
	ReconcileUpkeep(plot);
	SendRecord(c, OP_RealEstateSetCurrent, plot);
	if (plot.owner_type != 0 && !g_feeds_sent[c->CharacterID()].count(plot.id)) {
		SendContentFeed(c, plot);
	}
	if (IsOwner(c, plot)) {
		SendAccessTable(c, plot.id);
	}
}

bool Housing::HandleLotSquareClick(Client *c, const std::string &zone_short_name, uint32 door_id)
{
	if (!Enabled(c)) {
		return false;
	}
	HousingPlot plot;
	const uint32 hood = CurrentNeighborhoodId();
	if (!hood || !LoadPlotWhere(fmt::format("`zone` = '{}' AND `door_id` = {} AND `neighborhood_id` = {}",
		Strings::Escape(zone_short_name), door_id, hood), plot)) {
		c->Message(Chat::White, "This plot is not available yet.");
		return true;
	}
	if (!FindDefinition(plot.definition_id)) {
		c->Message(Chat::Red, fmt::format("Plot {} names definition {}, which does not exist.", plot.id,
			plot.definition_id).c_str());
		return true;
	}
	ReconcileUpkeep(plot);
	SendCatalog(c);
	SendPlotSearchRecord(c, plot);
	SendRecord(c, OP_RealEstateSetCurrent, plot);
	LogInfo("Housing: [{}] clicked lot square [{}]: plot [{}] '{}'", c->GetName(), door_id, plot.id, plot.address);
	return true;
}

// 0x45be: the 188-byte transaction body, the plot at +0x00, the chosen price and upkeep entries at
// +0xac / +0xb0. Answered with one non-zero byte (the client then shows the manage window) and the
// updated record.
void Housing::HandlePurchase(Client *c, const unsigned char *body, uint32 len)
{
	if (!Enabled(c) || !body || len < 0xB4) {
		return;
	}
	const uint32 plot_id    = ReadU32(body, 0x00);
	const uint32 price_key  = ReadU32(body, 0xAC);
	const uint32 upkeep_key = ReadU32(body, 0xB0);

	HousingPlot plot;
	if (!LoadPlotById(plot_id, plot)) {
		c->Message(Chat::Red, "That real estate does not exist.");
		return;
	}
	// Only a plot of the neighborhood the buyer is in (audit housing-11): the purchase window opens
	// from the lot square or this neighborhood's plot search, both in the plot's own zone.
	const auto &here = ZonePlots();
	if (std::none_of(here.begin(), here.end(), [plot_id](const HousingPlot &p) { return p.id == plot_id; })) {
		c->Message(Chat::Red, "You must be in that plot's neighborhood to buy it.");
		return;
	}
	if (plot.owner_type != 0) {
		c->Message(Chat::Red, "That real estate is already owned.");
		return;
	}
	if (const uint32 hood_guild = NeighborhoodGuild(plot.neighborhood_id);
	    hood_guild && (!c->IsInAGuild() || c->GuildID() != hood_guild)) {
		c->MessageString(Chat::Red, 5317); // a guild neighborhood, and not a member
		return;
	}
	const auto *def = FindDefinition(plot.definition_id);
	if (!def) {
		c->Message(Chat::Red, "That real estate is misconfigured and cannot be sold.");
		return;
	}

	const bool for_guild = def->f09 == 8;
	if (for_guild) {
		if (!c->IsInAGuild()) {
			c->Message(Chat::Red, "You must be in a guild to purchase a guild plot.");
			return;
		}
		if (!guild_mgr.CheckPermission(c->GuildID(), c->GuildRank(), GUILD_ACTION_REAL_ESTATE_GUILD_PLOT_BUY)) {
			c->Message(Chat::Red, "Your guild rank does not allow you to purchase a guild plot.");
			return;
		}
		const int min_members = RuleI(Housing, GuildPlotMinMembers);
		if (min_members > 1) {
			auto mq = database.QueryDatabase(fmt::format(
				"SELECT COUNT(*) FROM `guild_members` WHERE `guild_id` = {}", c->GuildID()));
			const int members = (mq.Success() && mq.RowCount()) ? Strings::ToInt(Col(mq.begin(), 0)) : 0;
			if (members < min_members) {
				c->MessageString(Chat::Red, 5426, std::to_string(members).c_str(), std::to_string(min_members).c_str());
				return;
			}
		}
		const int cap = RuleI(Housing, MaxGuildPlotsPerGuild);
		auto      gq  = database.QueryDatabase(fmt::format(
			"SELECT COUNT(*) FROM `house_plot` WHERE `owner_type` = 8 AND `owner_id` = {}", c->GuildID()));
		if (cap > 0 && (!gq.Success() || !gq.RowCount() || Strings::ToInt(Col(gq.begin(), 0)) >= cap)) {
			c->MessageString(Chat::Red, 750, std::to_string(cap).c_str());
			return;
		}
	} else {
		const int cap = RuleI(Housing, MaxPlotsPerCharacter);
		auto      oq  = database.QueryDatabase(fmt::format(
			"SELECT COUNT(*) FROM `house_plot` WHERE `owner_type` = 4 AND `owner_id` = {}", c->CharacterID()));
		if (oq.Success() && oq.RowCount() && Strings::ToInt(Col(oq.begin(), 0)) >= cap) {
			c->Message(Chat::Red, fmt::format("You already own the maximum of {} plots on this character.", cap).c_str());
			return;
		}
	}

	const HousingCost *price  = nullptr;
	const HousingCost *upkeep = nullptr;
	for (const auto &cost : def->costs) {
		if (def->PriceSetId() && cost.set_id == def->PriceSetId() && cost.id == price_key) {
			price = &cost;
		}
		if (def->UpkeepSetId() && cost.set_id == def->UpkeepSetId() && cost.id == upkeep_key) {
			upkeep = &cost;
		}
	}
	if (def->PriceSetId() && !price) {
		c->Message(Chat::Red, "That price option is no longer available. Reopen the plot and try again.");
		return;
	}
	(void) upkeep; // one upkeep plan per definition: the record names the set's first entry

	auto can_afford = [&](const HousingCost &cost) {
		if (cost.charge_amount == 0) {
			return true;
		}
		if (cost.charge_currency == 0) {
			return c->HasMoney(cost.charge_amount);
		}
		return cost.charge_amount <= 0x7FFFFFFFull &&
		       c->GetAlternateCurrencyValue(cost.charge_currency) >= cost.charge_amount;
	};
	if (price && !can_afford(*price)) {
		c->Message(Chat::Red, "You cannot afford that.");
		return;
	}

	auto left = database.QueryDatabase(fmt::format(
		"SELECT COUNT(*) FROM `house_object` WHERE `real_estate_id` = {}", plot.id));
	if (!left.Success() || Strings::ToInt(Col(left.begin(), 0)) != 0) {
		c->Message(Chat::Red, "This property still holds the last owner's belongings. Please choose another plot.");
		return;
	}

	const uint8       owner_type = for_guild ? 8 : 4;
	const uint32      owner_id   = for_guild ? c->GuildID() : c->CharacterID();
	const char       *gname      = for_guild ? guild_mgr.GetGuildName(owner_id) : nullptr;
	const std::string owner_name = for_guild ? std::string(gname ? gname : "") : std::string(c->GetName());
	const bool        free_up    = RuleB(Housing, UpkeepFree);

	// Reserve first (only a vacant row updates), then charge; a failed charge gives the plot back.
	auto reserve = database.QueryDatabase(fmt::format(
		"UPDATE `house_plot` SET `owner_type` = {}, `owner_id` = {}, `owner_name` = '{}', `purchased_at` = NOW(), "
		"`last_visit` = NOW(), `upkeep_paid_until` = {}, `escrow_balance` = 0, `expired_since` = NULL "
		"WHERE `id` = {} AND `owner_type` = 0",
		owner_type, owner_id, Strings::Escape(owner_name), free_up ? "NULL" : "NOW()", plot.id));
	if (!reserve.Success() || reserve.RowsAffected() != 1) {
		c->Message(Chat::Red, "Someone else bought that real estate first.");
		return;
	}
	bool paid = true;
	if (price && price->charge_amount) {
		if (price->charge_currency == 0) {
			paid = c->TakeMoneyFromPP(price->charge_amount, true);
		} else if (c->GetAlternateCurrencyValue(price->charge_currency) >= price->charge_amount) {
			c->AddAlternateCurrencyValue(price->charge_currency, -static_cast<int>(price->charge_amount));
		} else {
			paid = false;
		}
	}
	if (!paid) {
		database.QueryDatabase(fmt::format(
			"UPDATE `house_plot` SET `owner_type` = 0, `owner_id` = 0, `owner_name` = '', `purchased_at` = NULL, "
			"`upkeep_paid_until` = NULL WHERE `id` = {} AND `owner_type` = {} AND `owner_id` = {}",
			plot.id, owner_type, owner_id));
		c->Message(Chat::Red, "You cannot afford that.");
		return;
	}
	plot.owner_type = owner_type;
	plot.owner_id   = owner_id;
	plot.owner_name = owner_name;
	plot.expired_at = 0;

	// The fork's starter escrow: one week of upkeep, never more than the coin price paid.
	uint64 starter = free_up ? 0 : DailyUpkeep(plot) * 7;
	const uint64 paid_copper = (price && price->charge_currency == 0) ? price->charge_amount : 0;
	starter = std::min(starter, paid_copper);
	if (starter) {
		database.QueryDatabase(fmt::format("UPDATE `house_plot` SET `escrow_balance` = {} WHERE `id` = {}", starter,
			plot.id));
	}
	plot.escrow_balance = starter;
	g_pending_transfers.erase(plot.id); // no offer made before this purchase may move it (housing-1)

	InvalidateCaches();
	LogInfo("Housing: [{}] bought plot [{}] '{}' (price entry [{}], starter escrow [{}]cp)", c->GetName(), plot.id,
		plot.address, price ? price->id : 0, starter);

	std::vector<uint8> ack{1};
	Queue(c, OP_RealEstatePurchase, ack);
	SendRecord(c, OP_RealEstateRecordUpdate, plot);
	if (owner_type == 4) {
		SendOwnedEstateToggle(c, plot.id, true);
	}
	SendAccessTable(c, plot.id);
}

// 0x792c: sell / move out, the plot at +0x00. Answered on 0x66bf: 0 silent, 2 not the owner
// (5277), 8 not a member of the owning guild (751), anything else 5278 "has failed".
void Housing::HandleMoveOut(Client *c, const unsigned char *body, uint32 len)
{
	if (!Enabled(c) || !body || len < 4) {
		return;
	}
	auto result = [c](uint32 code) {
		std::vector<uint8> b;
		PutU32(b, code);
		Queue(c, OP_RealEstateMoveOutResult, b);
	};
	HousingPlot plot;
	if (!LoadPlotById(ReadU32(body, 0), plot) || plot.owner_type == 0) {
		result(1);
		return;
	}
	if (plot.owner_type == 8) {
		if (!c->IsInAGuild() || c->GuildID() != plot.owner_id) {
			result(8);
			return;
		}
		if (!guild_mgr.CheckPermission(c->GuildID(), c->GuildRank(), GUILD_ACTION_REAL_ESTATE_GUILD_PLOT_SELL)) {
			c->Message(Chat::Red, "Your guild rank does not allow you to sell a guild plot.");
			result(8);
			return;
		}
	} else if (plot.owner_id != c->CharacterID()) {
		result(2);
		return;
	}

	// The fork packs everything left on the plot into an eviction crate sent by parcel. That is not
	// ported: a plot with items on it cannot be sold until they are taken back.
	auto left = database.QueryDatabase(fmt::format(
		"SELECT COUNT(*) FROM `house_object` WHERE `real_estate_id` = {}", plot.id));
	if (!left.Success() || Strings::ToInt(Col(left.begin(), 0)) != 0) {
		c->Message(Chat::Red, "Take your placed and stored items back before you sell this plot.");
		result(1);
		return;
	}

	ReconcileUpkeep(plot);
	// The starter escrow is not refunded (housing-4), and a guild plot's escrow goes only to the
	// guild leader (housing-3): another officer may sell it once the escrow is empty.
	const uint64 refund = plot.escrow_balance - StarterEscrowLocked(plot);
	if (refund && !MayTakeGuildEscrow(c, plot)) {
		c->Message(Chat::Red, "Only the guild leader may sell a guild plot that still holds coin in escrow.");
		result(8);
		return;
	}
	auto cleared = database.QueryDatabase(fmt::format(
		"UPDATE `house_plot` SET `owner_type` = 0, `owner_id` = 0, `owner_name` = '', `purchased_at` = NULL, "
		"`upkeep_paid_until` = NULL, `escrow_balance` = 0, `expired_since` = NULL "
		"WHERE `id` = {} AND `owner_type` = {} AND `owner_id` = {} AND `escrow_balance` = {}",
		plot.id, plot.owner_type, plot.owner_id, plot.escrow_balance));
	if (!cleared.Success() || cleared.RowsAffected() != 1) {
		result(1);
		return;
	}
	if (refund) {
		c->AddMoneyToPP(refund, true);
	}
	g_pending_transfers.erase(plot.id); // an offer made before the sale dies with it (housing-1)
	database.QueryDatabase(fmt::format("DELETE FROM `house_access` WHERE `real_estate_id` = {}", plot.id));
	database.QueryDatabase(fmt::format("DELETE FROM `house_group_access` WHERE `real_estate_id` = {}", plot.id));
	database.QueryDatabase(fmt::format("DELETE FROM `house_club_access` WHERE `real_estate_id` = {}", plot.id));
	LogInfo("Housing: [{}] moved out of plot [{}], escrow [{}]cp refunded of [{}]cp", c->GetName(), plot.id,
		refund, plot.escrow_balance);

	const bool personal = plot.owner_type == 4;
	plot.owner_type     = 0;
	plot.owner_id       = 0;
	plot.owner_name.clear();
	plot.escrow_balance = 0;
	plot.expired_at     = 0;
	InvalidateCaches();
	result(0);
	SendRecord(c, OP_RealEstateRecordUpdate, plot);
	if (personal) {
		SendOwnedEstateToggle(c, plot.id, false);
	}
}

// Reads a fixed-length, possibly unterminated string out of a packet body.
static std::string ReadFixedString(const unsigned char *body, uint32 offset, uint32 max)
{
	uint32 n = 0;
	while (n < max && body[offset + n] != 0) {
		++n;
	}
	return std::string(reinterpret_cast<const char *>(body + offset), n);
}

// 0x507f: transfer the plot at +0x00 to the player named at +0x6c (64 bytes). The client only
// offers this for a player-owned plot the requester owns (RealEstate_CanTransferPlotToTarget). We
// hand the named player the 0x5a63 offer; they answer on 0x5a63 (see HandleTransferAccept).
void Housing::HandleTransfer(Client *c, const unsigned char *body, uint32 len)
{
	if (!Enabled(c) || !body || len < 0xbc) {
		return;
	}
	const uint32    plot_id = ReadU32(body, 0);
	const std::string target = ReadFixedString(body, 0x6c, 64);
	if (target.empty()) {
		return;
	}

	HousingPlot plot;
	if (!LoadPlotById(plot_id, plot) || plot.owner_type != 4 || plot.owner_id != c->CharacterID()) {
		// The client's own gate already refuses a plot the requester does not own; this is the
		// server-side backstop. 0x68ba code 2 = "you don't own this".
		SendTransferResult(c, 2);
		return;
	}

	Client *to = entity_list.GetClientByName(target.c_str());
	if (!to || to == c) {
		SendTransferResult(c, 1);
		return;
	}
	if (const uint32 hood_guild = NeighborhoodGuild(plot.neighborhood_id);
	    hood_guild && (!to->IsInAGuild() || to->GuildID() != hood_guild)) {
		c->MessageString(Chat::Red, 5318); // a guild neighborhood, and the target is not a member
		SendTransferResult(c, 1);
		return;
	}

	// The receiver's client answers an offer only for an estate whose record it holds; otherwise it
	// echoes the body with +0xb9 = 0, a decline, whatever was clicked (hailstone-client
	// src/net/game_connection_player.cpp:660-671). So the record goes first (0x63fd adds it without
	// changing the current estate: game_connection_real_estate.cpp:83-89). Audit housing-2.
	ReconcileUpkeep(plot);
	SendRecord(to, OP_RealEstateRecordUpdate, plot);

	// Hand the receiver the offer: a 0xbc transaction body, the plot at +0x00, the requester's
	// name at +0x0c (the prompt's %2, eqstr 7636 "Do you wish to accept %1 from %2?": client
	// game_connection_real_estate.cpp:274-288; audit housing-14) and at +0x6c (as before). The
	// receiver answers on 0x5a63 (+0xb9 = yes/no).
	std::vector<uint8> offer(0xbc, 0);
	memcpy(offer.data() + 0x00, &plot_id, sizeof(plot_id));
	const char *from_name = c->GetName();
	const uint32 nlen    = std::min<uint32>(63, (uint32)strlen(from_name));
	memcpy(offer.data() + 0x0c, from_name, nlen);
	memcpy(offer.data() + 0x6c, from_name, nlen);
	Queue(to, OP_RealEstateOffer, offer);

	// Remember who offered it to whom, and until when: only this recipient may accept, only in time,
	// and only while the offerer still owns the plot.
	g_pending_transfers[plot_id] = {to->CharacterID(), c->CharacterID(), Timer::GetCurrentTime() + kTransferOfferMs};

	LogInfo("Housing: [{}] offered plot [{}] to [{}]", c->GetName(), plot_id, target);
}

// 0x5a63: the receiver's answer to an offer. The client echoes the offer body back with +0xb9 = 1
// (accept) or 0 (decline); the plot is at +0x00. On accept the plot changes hands.
void Housing::HandleTransferAccept(Client *c, const unsigned char *body, uint32 len)
{
	if (!Enabled(c) || !body || len < 0xbc) {
		return;
	}
	const uint32 plot_id = ReadU32(body, 0);
	const bool   accept  = body[0xb9] != 0;
	auto         it      = g_pending_transfers.find(plot_id);
	if (it != g_pending_transfers.end() && TransferExpired(it->second)) {
		g_pending_transfers.erase(it);
		it = g_pending_transfers.end();
	}
	if (!accept) {
		// A decline just prints eqstr 7638 on the client. Drop the offer so the owner can make it
		// again, but only for the recipient or the offerer: anyone else's 0x5a63 would otherwise
		// cancel offers they are not party to.
		if (it != g_pending_transfers.end() &&
		    (it->second.recipient == c->CharacterID() || it->second.offerer == c->CharacterID())) {
			g_pending_transfers.erase(it);
		}
		return;
	}

	// The accept must come from the exact player the plot was offered to. Without this a client could
	// forge a 0x5a63 for an arbitrary plot id and take it.
	if (it == g_pending_transfers.end() || it->second.recipient != c->CharacterID()) {
		SendTransferResult(c, 1);
		return;
	}
	// The offer is spent whatever happens next.
	const PendingTransfer offer = it->second;
	g_pending_transfers.erase(it);

	HousingPlot plot;
	if (!LoadPlotById(plot_id, plot)) {
		SendTransferResult(c, 1);
		return;
	}
	// Only a player-owned plot can change hands, and only while the player who offered it still owns
	// it: a sale (and a later buyer) voids the offer (audit housing-1).
	if (plot.owner_type != 4 || plot.owner_id != offer.offerer) {
		SendTransferResult(c, 2);
		return;
	}
	if (const uint32 hood_guild = NeighborhoodGuild(plot.neighborhood_id);
	    hood_guild && (!c->IsInAGuild() || c->GuildID() != hood_guild)) {
		c->MessageString(Chat::Red, 5318);
		SendTransferResult(c, 1);
		return;
	}
	// The recipient's plot cap applies as it does to a purchase (audit housing-13).
	{
		const int cap = RuleI(Housing, MaxPlotsPerCharacter);
		auto      oq  = database.QueryDatabase(fmt::format(
			"SELECT COUNT(*) FROM `house_plot` WHERE `owner_type` = 4 AND `owner_id` = {}", c->CharacterID()));
		if (!oq.Success() || !oq.RowCount() || Strings::ToInt(Col(oq.begin(), 0)) >= cap) {
			c->Message(Chat::Red, fmt::format("You already own the maximum of {} plots on this character.", cap).c_str());
			SendTransferResult(c, 1);
			return;
		}
	}

	const uint32    new_owner = c->CharacterID();
	const std::string new_name = c->GetName();
	auto updated = database.QueryDatabase(fmt::format(
		"UPDATE `house_plot` SET `owner_type` = 4, `owner_id` = {}, `owner_name` = '{}' WHERE `id` = {} "
		"AND `owner_type` = 4 AND `owner_id` = {}",
		new_owner, Strings::Escape(new_name), plot_id, offer.offerer));
	if (!updated.Success() || updated.RowsAffected() != 1) {
		SendTransferResult(c, 1);
		return;
	}

	// The old owner's access to the plot goes with the change; the new owner gets fresh access.
	database.QueryDatabase(fmt::format("DELETE FROM `house_access` WHERE `real_estate_id` = {}", plot_id));
	database.QueryDatabase(fmt::format("DELETE FROM `house_group_access` WHERE `real_estate_id` = {}", plot_id));
	database.QueryDatabase(fmt::format("DELETE FROM `house_club_access` WHERE `real_estate_id` = {}", plot_id));
	LogInfo("Housing: plot [{}] transferred to [{}] ({})", plot_id, new_name, new_owner);

	plot.owner_type = 4; // a personal plot (as purchase sets it; guild plots are 8)
	plot.owner_id   = new_owner;
	plot.owner_name = new_name;
	InvalidateCaches();

	// Tell everyone in the zone the record changed, and give the new owner the access table.
	{
		std::vector<uint8> rec;
		PutRecord(rec, plot);
		QueueAll(OP_RealEstateRecordUpdate, rec);
	}
	SendTransferResult(c, 0);
	SendAccessTable(c, plot_id);
	SendOwnedEstateToggle(c, plot_id, true);
	if (Client *from = entity_list.GetClientByCharID(offer.offerer); from && Enabled(from)) {
		SendOwnedEstateToggle(from, plot_id, false);
	}
}

// 0x68ba: u32 code. 0 success, 2 not the owner, 3 transfer-specific, anything else a generic refusal.
void Housing::SendTransferResult(Client *c, uint32 code)
{
	std::vector<uint8> body;
	PutU32(body, code);
	Queue(c, OP_RealEstateTransferResult, body);
}

// 0x6573: the client's RealEstateOptOut toggle. Body is {re (u32), opt_out (u32)}. The owner flips a
// per-plot flag; we persist it and broadcast the record so the toggle state sticks across clients.
void Housing::HandleOptOut(Client *c, const unsigned char *body, uint32 len)
{
	if (!Enabled(c) || !body || len < 8) {
		return;
	}
	const uint32 plot_id = ReadU32(body, 0x00);
	const uint32 opt_out = ReadU32(body, 0x04) ? 1 : 0;

	HousingPlot plot;
	if (!LoadPlotById(plot_id, plot) || plot.owner_type != 4 || plot.owner_id != c->CharacterID()) {
		return; // only the owner may toggle their own plot
	}

	auto updated = database.QueryDatabase(fmt::format(
		"UPDATE `house_plot` SET `opt_out` = {} WHERE `id` = {} AND `owner_type` = 4 AND `owner_id` = {}",
		opt_out, plot_id, c->CharacterID()));
	if (!updated.Success() || updated.RowsAffected() != 1) {
		return;
	}

	plot.opt_out = static_cast<uint8>(opt_out);
	InvalidateCaches();

	std::vector<uint8> rec;
	PutRecord(rec, plot);
	QueueAll(OP_RealEstateRecordUpdate, rec);
}

// Drop any pending transfer offer this character made or was made, and any that has expired, so a
// disconnecting client leaves no dangling entry.
void Housing::OnClientDisconnect(Client *c)
{
	if (!c) {
		return;
	}
	const uint32 cid = c->CharacterID();
	g_occupancy.erase(cid);
	g_last_travel_ms.erase(cid);
	for (auto it = g_pending_transfers.begin(); it != g_pending_transfers.end();) {
		if (it->second.recipient == cid || it->second.offerer == cid || TransferExpired(it->second)) {
			it = g_pending_transfers.erase(it);
		} else {
			++it;
		}
	}
}

// 0x3146: u32 re; 7 x {u32 group, u32 bits}; u32 n x {str name, u32 group}. Names starting '_'
// are Owner's Clubs. The table is replaced and echoed on 0x485d.
void Housing::HandleSaveAccess(Client *c, const unsigned char *body, uint32 len)
{
	if (!Enabled(c) || !body || len < 8) {
		return;
	}
	HousingPlot plot;
	if (!LoadPlotById(ReadU32(body, 0), plot) || plot.owner_type == 0) {
		c->Message(Chat::Red, "You are not standing on any real estate.");
		return;
	}
	const uint32 own = EffectiveGrant(c, plot);
	if (!(own & HousePerm_Manage)) {
		SendResult(c, Result::OwnerOnly);
		return;
	}

	uint32 cursor = 4;
	std::vector<std::pair<uint32, uint32>> groups;
	for (int g = 0; g < 7 && cursor + 8 <= len; ++g) {
		const uint32 gi = ReadU32(body, cursor);
		const uint32 gr = ReadU32(body, cursor + 4);
		cursor += 8;
		if (gi <= 6) {
			groups.emplace_back(gi, gr & HousePerm_All);
		}
	}
	if (cursor + 4 > len) {
		return;
	}
	const uint32 n = ReadU32(body, cursor);
	cursor += 4;

	struct Person { std::string name; uint32 group; uint32 char_id; };
	std::vector<Person>                         people;
	std::vector<std::pair<std::string, uint32>> clubs;
	std::vector<std::string>                    rejected;
	for (uint32 i = 0; i < n && cursor + 4 <= len; ++i) {
		const uint32 nlen = ReadU32(body, cursor);
		cursor += 4;
		if (nlen == 0 || nlen > 64 || cursor + nlen + 4 > len) {
			break;
		}
		std::string name(reinterpret_cast<const char *>(body + cursor), nlen);
		name = name.substr(0, name.find('\0'));
		cursor += nlen;
		const uint32 group = ReadU32(body, cursor);
		cursor += 4;
		if (!name.empty() && (name[0] == '_' || name == "Fellowship")) {
			clubs.emplace_back(name, group);
			continue;
		}
		const uint32 id = database.GetCharacterID(name);
		if (!id) {
			rejected.push_back(name);
			continue;
		}
		people.push_back({name, group, id});
	}

	// A manager who is not the owner cannot give or take more than they hold, nor change themselves.
	if (!IsOwner(c, plot)) {
		uint32 old_masks[7], new_masks[7];
		LoadGroupMasks(plot.id, old_masks);
		std::copy(old_masks, old_masks + 7, new_masks);
		for (const auto &g : groups) {
			new_masks[g.first] = g.second;
		}
		for (int g = 0; g < 7; ++g) {
			if ((old_masks[g] ^ new_masks[g]) & ~own) {
				c->Message(Chat::Red, "You cannot change a permission you do not hold yourself.");
				SendAccessTable(c, plot.id);
				return;
			}
		}
		for (const auto &p : people) {
			if (p.char_id == c->CharacterID() || (p.group <= 6 && (new_masks[p.group] & ~own))) {
				c->Message(Chat::Red, "You cannot give or take away more access than you have yourself.");
				SendAccessTable(c, plot.id);
				return;
			}
		}
		// Owner's Clubs too (audit housing-6): a club row grants its group to every guildmate of a rank
		// or every fellowship member, the manager included. A group index above 6 reads as group 0.
		for (const auto &cl : clubs) {
			if (new_masks[cl.second <= 6 ? cl.second : 0] & ~own) {
				c->Message(Chat::Red, "You cannot give or take away more access than you have yourself.");
				SendAccessTable(c, plot.id);
				return;
			}
		}
	}

	database.QueryDatabase(fmt::format("DELETE FROM `house_access` WHERE `real_estate_id` = {}", plot.id));
	for (const auto &p : people) {
		database.QueryDatabase(fmt::format(
			"INSERT INTO `house_access` (`real_estate_id`,`character_id`,`character_name`,`group_index`) "
			"VALUES ({}, {}, '{}', {})", plot.id, p.char_id, Strings::Escape(p.name), p.group));
	}
	database.QueryDatabase(fmt::format("DELETE FROM `house_group_access` WHERE `real_estate_id` = {}", plot.id));
	for (const auto &g : groups) {
		database.QueryDatabase(fmt::format(
			"INSERT INTO `house_group_access` (`real_estate_id`,`group_index`,`granted`) VALUES ({}, {}, {})",
			plot.id, g.first, g.second));
	}
	database.QueryDatabase(fmt::format("DELETE FROM `house_club_access` WHERE `real_estate_id` = {}", plot.id));
	for (const auto &cl : clubs) {
		database.QueryDatabase(fmt::format(
			"INSERT INTO `house_club_access` (`real_estate_id`,`club_token`,`group_index`) VALUES ({}, '{}', {})",
			plot.id, Strings::Escape(cl.first), cl.second));
	}
	for (const auto &r : rejected) {
		c->Message(Chat::Red, fmt::format("'{}' is not a valid character name -- not added to access.", r).c_str());
	}
	SendAccessTable(c, plot.id);
	LogInfo("Housing: [{}] saved access on plot [{}]: [{}] people, [{}] clubs, [{}] rejected", c->GetName(),
		plot.id, people.size(), clubs.size(), rejected.size());
}

// 0x2aa6: u32 action, re, f8; cstr address; cstr owner; u8; u32; u32 n x {u32 currency, u32 coin
// type (3 platinum .. 0 copper), u64 amount}. Actions: 0 deposit (the cursor's coin first), 1
// withdraw, 3 add a day, 4 add a week, 7 withdraw all. The answer is the updated record.
void Housing::HandleEscrow(Client *c, const unsigned char *body, uint32 len)
{
	if (!Enabled(c) || !body || len < 12) {
		return;
	}
	const uint32 action = ReadU32(body, 0);
	uint32       cursor = 12;
	auto skip_cstr = [&]() {
		while (cursor < len && body[cursor] != 0) {
			++cursor;
		}
		++cursor;
	};
	skip_cstr();
	skip_cstr();
	cursor += 1 + 4;
	uint32 currency = 0, coin_type = 0;
	uint64 amount   = 0;
	bool   have_entry = false;
	if (cursor + 4 <= len && ReadU32(body, cursor) > 0 && cursor + 4 + 16 <= len) {
		currency  = ReadU32(body, cursor + 4);
		coin_type = ReadU32(body, cursor + 8);
		memcpy(&amount, body + cursor + 12, sizeof(amount));
		have_entry = true;
	}

	HousingPlot plot;
	if (!LoadPlotById(ReadU32(body, 4), plot) || plot.owner_type == 0) {
		c->Message(Chat::Red, "Nobody owns this property, so it has no escrow account.");
		return;
	}
	ReconcileUpkeep(plot);
	static const uint64 kMult[4] = {1, 10, 100, 1000};

	if (action == 1 || action == 7) {
		if (!(EffectiveGrant(c, plot) & HousePerm_WithdrawUpkeep)) {
			c->MessageString(Chat::Red, 5412); // "...you do not have withdraw upkeep access."
			return;
		}
		if (!MayTakeGuildEscrow(c, plot)) {
			c->Message(Chat::Red, "Only the guild leader may withdraw coin from a guild plot's escrow.");
			SendRecord(c, OP_RealEstateRecordUpdate, plot);
			return;
		}
		// The starter escrow stays in for upkeep (housing-4).
		const uint64 locked    = StarterEscrowLocked(plot);
		const uint64 available = plot.escrow_balance - locked;
		uint64       copper    = available;
		if (action == 1) {
			if (!have_entry || currency != 0 || coin_type > 3 || amount == 0) {
				c->Message(Chat::Red, "Only coin can be moved into or out of escrow.");
				return;
			}
			// amount is a client u64: cap it before the multiply so it cannot wrap.
			copper = std::min<uint64>(std::min<uint64>(amount, available) * kMult[coin_type], available);
		}
		if (copper == 0) {
			if (locked) {
				c->Message(Chat::Yellow, "The starter escrow paid in with the purchase can only be spent on upkeep.");
			}
			SendRecord(c, OP_RealEstateRecordUpdate, plot);
			return;
		}
		auto taken = database.QueryDatabase(fmt::format(
			"UPDATE `house_plot` SET `escrow_balance` = `escrow_balance` - {0} WHERE `id` = {1} AND `escrow_balance` >= {0}",
			copper, plot.id));
		if (!taken.Success() || taken.RowsAffected() != 1) {
			c->Message(Chat::Red, "The escrow balance changed. Please try again.");
		} else {
			plot.escrow_balance -= copper;
			c->AddMoneyToPP(copper, true);
			LogInfo("Housing: [{}] withdrew [{}]cp from plot [{}] escrow", c->GetName(), copper, plot.id);
		}
		SendRecord(c, OP_RealEstateRecordUpdate, plot);
		return;
	}

	if (RuleB(Housing, UpkeepFree)) {
		c->Message(Chat::Yellow, "Upkeep is free: this property never expires, so there is nothing to pay into escrow.");
		SendRecord(c, OP_RealEstateRecordUpdate, plot);
		return;
	}

	uint64 copper = 0;
	if (action == 0) {
		if (!have_entry || currency != 0 || coin_type > 3 || amount == 0 || amount > 0x7FFFFFFFull) {
			c->Message(Chat::Red, "Only coin can be moved into or out of escrow.");
			return;
		}
		copper = amount * kMult[coin_type];
		auto  &pp    = c->GetPP();
		int32 *field = coin_type == 3 ? &pp.platinum_cursor : coin_type == 2 ? &pp.gold_cursor :
		               coin_type == 1 ? &pp.silver_cursor : &pp.copper_cursor;
		const uint64 on_cursor   = *field > 0 ? static_cast<uint64>(*field) : 0;
		const uint64 from_cursor = std::min(amount, on_cursor);
		const uint64 remainder   = (amount - from_cursor) * kMult[coin_type];
		if (remainder && !c->HasMoney(remainder)) {
			c->Message(Chat::Red, "You do not have that much coin to deposit into escrow.");
			return;
		}
		*field -= static_cast<int32>(from_cursor);
		if (remainder && !c->TakeMoneyFromPP(remainder, false)) {
			*field += static_cast<int32>(from_cursor);
			c->SendMoneyUpdate();
			c->Message(Chat::Red, "You do not have that much coin to deposit into escrow.");
			return;
		}
		c->SendMoneyUpdate();
		c->SaveCurrency();
	} else if (action == 3 || action == 4) {
		copper = DailyUpkeep(plot) * (action == 4 ? 7 : 1);
		if (copper == 0) {
			return;
		}
		if (!c->HasMoney(copper) || !c->TakeMoneyFromPP(copper, true)) {
			c->Message(Chat::Red, "You do not have enough coin to add that much upkeep.");
			return;
		}
	} else {
		LogInfo("Housing: escrow action [{}] from [{}] not handled", action, c->GetName());
		return;
	}
	database.QueryDatabase(fmt::format(
		"UPDATE `house_plot` SET `escrow_balance` = `escrow_balance` + {}, `expired_since` = NULL, "
		"`upkeep_paid_until` = COALESCE(`upkeep_paid_until`, NOW()) WHERE `id` = {}", copper, plot.id));
	plot.escrow_balance += copper;
	plot.expired_at = 0;
	LogInfo("Housing: [{}] paid [{}]cp into plot [{}] escrow (action [{}])", c->GetName(), copper, plot.id, action);
	SendRecord(c, OP_RealEstateRecordUpdate, plot);
}

// 0x2691 C->S (224 bytes): u32 subtype (0 my plots, 1 my items, 2 a neighborhood's owners, 4/5
// the plot search), u32 id, u32 0, char[80], char[64] (the plot search's name), char[64], ...
void Housing::HandleSearchRequest(Client *c, const unsigned char *body, uint32 len)
{
	if (!Enabled(c) || !body || len < 8) {
		return;
	}
	const uint32 subtype = ReadU32(body, 0);
	const uint32 id      = ReadU32(body, 4);

	std::string text;
	const struct { uint32 off, cap; } slots[] = {{0x0C, 80}, {0x5C, 64}, {0x9C, 64}};
	for (const auto &s : slots) {
		if (len >= s.off + s.cap && body[s.off]) {
			const char *p = reinterpret_cast<const char *>(body + s.off);
			text.assign(p, strnlen(p, s.cap));
			break;
		}
	}
	auto contains = [](const std::string &hay, const std::string &needle) {
		return std::search(hay.begin(), hay.end(), needle.begin(), needle.end(),
			[](char a, char b) { return tolower(a) == tolower(b); }) != hay.end();
	};

	std::vector<uint8> b;
	if (subtype == 2) {
		// The owner panes: u16 n x str player, u16 m x u32 guild.
		std::vector<std::string> players;
		std::vector<uint32>      guilds;
		auto r = database.QueryDatabase(fmt::format(
			"SELECT `owner_type`, `owner_id`, `owner_name` FROM `house_plot` WHERE `neighborhood_id` = {} "
			"AND `owner_type` <> 0 ORDER BY `id`", id));
		for (auto row = r.begin(); r.Success() && row != r.end(); ++row) {
			if (ColU32(row, 0) == 8) {
				guilds.push_back(ColU32(row, 1));
			} else if (!Col(row, 2).empty()) {
				players.push_back(Col(row, 2));
			}
		}
		PutU32(b, 0);
		PutU8(b, 10);
		PutU32(b, 2);
		PutU16(b, static_cast<uint16>(players.size()));
		for (const auto &p : players) {
			PutLStr(b, p);
		}
		PutU16(b, static_cast<uint16>(guilds.size()));
		for (uint32 g : guilds) {
			PutU32(b, g);
		}
		Queue(c, OP_RealEstateSearch, b);
		return;
	}

	if (subtype > 2) {
		// The plot search window of the neighborhood the player is in: u16 n, str title, n x {u32 icon,
		// u32 type, u32 re, str owner, str address}.
		const uint32 hood = CurrentNeighborhoodId();
		if (!hood) {
			c->Message(Chat::Red, "This is not a neighborhood.");
			return;
		}
		const bool mine_only = subtype == 5;
		struct Row { uint32 icon, type, id; std::string owner, address; };
		std::vector<Row> rows;
		auto r = database.QueryDatabase(fmt::format(
			"SELECT `id`, `owner_type`, `owner_id`, `owner_name`, `address`, `icon`, `definition_id` FROM `house_plot` "
			"WHERE `neighborhood_id` = {} ORDER BY `id`", hood));
		for (auto row = r.begin(); r.Success() && row != r.end(); ++row) {
			Row x;
			x.id      = ColU32(row, 0);
			const uint32 ot  = ColU32(row, 1);
			const uint32 oid = ColU32(row, 2);
			x.owner   = Col(row, 3);
			x.address = WithNeighborhood(Col(row, 4), hood);
			x.icon    = ColU32(row, 5) ? ColU32(row, 5) : 3337;
			x.type    = IsGuildPlotDefinition(ColU32(row, 6)) ? 8 : 4;
			if (mine_only && !((ot == 4 && oid == c->CharacterID()) || (ot == 8 && c->IsInAGuild() && oid == c->GuildID()))) {
				continue;
			}
			if (!mine_only && !text.empty() && !contains(x.address, text) && !contains(x.owner, text)) {
				continue;
			}
			rows.push_back(std::move(x));
		}
		PutU32(b, 0);
		PutU8(b, 0);
		PutU32(b, 4);
		PutU16(b, static_cast<uint16>(rows.size()));
		PutLStr(b, NeighborhoodName(hood));
		for (const auto &x : rows) {
			PutU32(b, x.icon);
			PutU32(b, x.type);
			PutU32(b, x.id);
			PutLStr(b, x.owner);
			PutLStr(b, x.address);
		}
		Queue(c, OP_RealEstateSearch, b);
		return;
	}

	// The neighborhood window. Subtype 1, or 0 with no text: mine only.
	SendNeighborhoodList(c, text, subtype == 1 || text.empty());
}

// The neighborhood window: all neighborhoods whose name contains `text`, or only those where the
// player (or their guild) owns a plot. Also what the neighborhood's void portal (opentype 159) opens.
void Housing::SendNeighborhoodList(Client *c, const std::string &text, bool mine_only)
{
	if (!Enabled(c)) {
		return;
	}
	auto contains = [](const std::string &hay, const std::string &needle) {
		return std::search(hay.begin(), hay.end(), needle.begin(), needle.end(),
			[](char x, char y) { return tolower(x) == tolower(y); }) != hay.end();
	};
	std::vector<uint8> b;
	// The neighborhood window: u16 n, u8 show, [u32 header id], n x {u32 id, str name, u32 guild (-1
	// none), u32 player plots, used, guild plots, used}.
	struct Hood { uint32 id; std::string name; uint32 guild, pt, pu, gt, gu; };
	std::vector<Hood> hoods;
	auto r = database.QueryDatabase(
		"SELECT n.`id`, n.`name`, n.`owner_type`, n.`owner_id`, "
		"SUM(d.`f09` <> 8), SUM(d.`f09` <> 8 AND p.`owner_type` <> 0), "
		"SUM(d.`f09` = 8), SUM(d.`f09` = 8 AND p.`owner_type` <> 0) "
		"FROM `house_neighborhood` n LEFT JOIN `house_plot` p ON p.`neighborhood_id` = n.`id` "
		"LEFT JOIN `house_definition` d ON d.`id` = p.`definition_id` GROUP BY n.`id` ORDER BY n.`id`");
	for (auto row = r.begin(); r.Success() && row != r.end(); ++row) {
		Hood h{ColU32(row, 0), Col(row, 1), ColU32(row, 2) == 8 ? ColU32(row, 3) : 0xFFFFFFFFu,
		       ColU32(row, 4), ColU32(row, 5), ColU32(row, 6), ColU32(row, 7)};
		if (mine_only) {
			auto own = database.QueryDatabase(fmt::format(
				"SELECT 1 FROM `house_plot` WHERE `neighborhood_id` = {} AND ((`owner_type` = 4 AND `owner_id` = {}) "
				"OR (`owner_type` = 8 AND `owner_id` = {})) LIMIT 1", h.id, c->CharacterID(),
				c->IsInAGuild() ? c->GuildID() : 0xFFFFFFFFu));
			if (!own.Success() || !own.RowCount()) {
				continue;
			}
		} else if (!contains(h.name, text)) {
			continue;
		}
		hoods.push_back(std::move(h));
	}
	PutU32(b, 0);
	PutU8(b, 0);
	PutU32(b, 1);
	PutU16(b, static_cast<uint16>(hoods.size()));
	PutU8(b, 1);
	if (!hoods.empty()) {
		PutU32(b, hoods.front().id);
		for (const auto &h : hoods) {
			PutU32(b, h.id);
			PutLStr(b, h.name);
			PutU32(b, h.guild);
			PutU32(b, h.pt);
			PutU32(b, h.pu);
			PutU32(b, h.gt);
			PutU32(b, h.gu);
		}
	}
	Queue(c, OP_RealEstateSearch, b);
}

// 0x218c: {u32 id, u32 secondary (-1 none), 0}. A plot id flings the player to it (in its
// neighborhood); a neighborhood id moves them to the neighborhood's safe point.
void Housing::HandleTravel(Client *c, const unsigned char *body, uint32 len)
{
	if (!Enabled(c) || !body || len < 4) {
		return;
	}
	const uint32 target = ReadU32(body, 0);
	if (!target || target == 0xFFFFFFFFu) {
		return;
	}
	if (c->GetAggroCount() > 0) {
		c->Message(Chat::Red, "You cannot travel while you are in combat.");
		return;
	}
	// Travel is the neighborhood portals' service, not a free evacuation (audit housing-11): it works
	// in a neighborhood or in a zone listed in Housing:TravelFromZones (the guild lobby's portal
	// opens the same window), with a short per-character cooldown.
	if (!zone) {
		return;
	}
	if (!CurrentNeighborhoodId()) {
		const std::string from = RuleS(Housing, TravelFromZones);
		bool allowed = from.empty();
		for (auto z : Strings::Split(from, ',')) {
			if (Strings::EqualFold(Strings::Trim(z), zone->GetShortName())) {
				allowed = true;
				break;
			}
		}
		if (!allowed) {
			c->Message(Chat::Red, "You can only travel to real estate from a neighborhood or the Guild Lobby.");
			return;
		}
	}
	const uint32 cooldown_ms = static_cast<uint32>(std::max(0, RuleI(Housing, TravelCooldownSeconds))) * 1000;
	const uint32 now_ms      = Timer::GetCurrentTime();
	if (cooldown_ms) {
		auto last = g_last_travel_ms.find(c->CharacterID());
		if (last != g_last_travel_ms.end() && now_ms - last->second < cooldown_ms) {
			c->Message(Chat::Red, "You must wait a moment before traveling again.");
			return;
		}
	}
	const uint32 hood_id = target >= kNeighborhoodEstateBase ? target - kNeighborhoodEstateBase : target;
	auto q = database.QueryDatabase(fmt::format(
		"SELECT n.`zone`, n.`instance_id`, p.`x`, p.`y`, p.`z` FROM `house_plot` p "
		"JOIN `house_neighborhood` n ON n.`id` = p.`neighborhood_id` WHERE p.`id` = {} "
		"UNION ALL SELECT `zone`, `instance_id`, NULL, NULL, NULL FROM `house_neighborhood` WHERE `id` = {} LIMIT 1",
		target, hood_id));
	if (!q.Success() || !q.RowCount()) {
		return;
	}
	auto         row      = q.begin();
	const uint32 zone_id  = ZoneID(Col(row, 0).c_str());
	const uint32 instance = ColU32(row, 1);
	const bool   to_plot  = row[2] != nullptr;
	if (!zone_id) {
		return;
	}
	g_last_travel_ms[c->CharacterID()] = now_ms;
	if (to_plot) {
		const float x = ColF(row, 2), y = ColF(row, 3), z = ColF(row, 4);
		if (zone && zone->GetZoneID() == zone_id && zone->GetInstanceID() == instance) {
			c->Fling(23.0f, x, y, z, true, false, false);
		} else {
			c->MovePC(zone_id, instance, x, y, z, 0.0f, 1);
		}
		return;
	}
	if (zone && zone->GetZoneID() == zone_id && zone->GetInstanceID() == instance) {
		c->Message(Chat::White, "You are already here.");
		return;
	}
	c->GoToSafeCoords(static_cast<uint16>(zone_id), static_cast<uint16>(instance));
}

void Housing::HandleLeaveRealEstate(Client *c)
{
	if (!Enabled(c) || !zone) {
		return;
	}
	if (CurrentNeighborhoodId() && c->GetHousingPlotId()) {
		c->GoToSafeCoords(zone->GetZoneID(), zone->GetInstanceID());
		return;
	}
	c->Message(Chat::Yellow, "You are not on a property.");
}

// 0x21ec (768 bytes): the right-click menu of an items window row. The reply carries the row's
// key, ids and name and 40 entries {type, parameter, text id, group} at +0x6c (unused: -1).
void Housing::HandleObjectMenu(Client *c, const unsigned char *body, uint32 len)
{
	if (!Enabled(c) || !body || len < 0x28) {
		return;
	}
	const uint32 estate    = ReadU32(body, 0x20);
	const uint32 object_id = ReadU32(body, 0x24);
	// Only an object of a plot in this zone, as HandleInspect: the menu spawns an NPC item's NPC at
	// the row's coordinates, which belong to the plot's own zone (audit housing-7).
	const auto &plots = ZonePlots();
	if (std::none_of(plots.begin(), plots.end(), [estate](const HousingPlot &p) { return p.id == estate; })) {
		return;
	}
	StoredObject s;
	if (!estate || !LoadObject(object_id, estate, s)) {
		return;
	}
	const EQ::ItemData *item = database.GetItem(s.item_id);

	std::vector<uint8> out(768, 0);
	auto put = [&out](size_t off, uint32 v) { memcpy(&out[off], &v, sizeof(uint32)); };
	const std::string key = ObjectKey(s.id);
	memcpy(&out[0x00], key.c_str(), 16);
	memset(&out[0x14], 0xFF, 10);
	put(0x20, estate);
	put(0x24, object_id);
	if (s.is_npc) {
		// The spawned NPC's id at +0x28 (client real_estate_packets.h:325).
		if (NPC *n = EnsureNpc(s)) {
			put(0x28, n->GetID());
		}
	}
	if (item) {
		memcpy(&out[0x2C], item->Name, std::min<size_t>(strlen(item->Name), 0x3F));
	}
	// The fork's menu, from live: Adjust Placement, Place, Move to Storage, Move to Inventory,
	// Inspect, Show Items, Help.
	const uint32 rows[][3] = {
		{2, 0, 5244}, {2, 1, 719}, {3, 0xFFFFFFFF, 718}, {4, 0xFFFFFFFF, 724},
		{7, 0xFFFFFFFF, 720}, {0xB, 0xFFFFFFFF, 5285}, {0xE, 0xFFFFFFFF, 13300},
	};
	memset(&out[0x6C], 0xFF, 40 * 16);
	uint32 i = 0;
	for (const auto &r : rows) {
		const size_t e = 0x6C + i++ * 16;
		put(e, r[0]);
		put(e + 4, r[1]);
		put(e + 8, r[2]);
		put(e + 12, 0xFFFFFFFF);
	}
	put(0x2EC, 0);
	put(0x2F0, len >= 0x2F8 ? ReadU32(body, 0x2F0) : 0);
	put(0x2F4, len >= 0x2F8 ? ReadU32(body, 0x2F4) : 0);
	put(0x2F8, estate);
	put(0x2FC, 0);
	Queue(c, OP_RealEstateObjectMenu, out);
}

// 0x626e (60 bytes): +0x00 the item's 16-digit serial, +0x14 the item index, +0x20 re and +0x24
// item (-1 for an inventory item; a stored or placed row's ids otherwise). Answered with the place
// reply, which starts placement mode at the player.
void Housing::HandlePlaceRequest(Client *c, const unsigned char *body, uint32 len)
{
	if (!Enabled(c)) {
		return;
	}
	if (!body || len < 0x28) {
		SendResult(c, Result::Generic);
		return;
	}
	HousingPlot plot;
	if (!StandingPlot(c, plot) || plot.owner_type == 0) {
		c->Message(Chat::Red, "You must be standing on a property to place an item.");
		SendResult(c, Result::NotInThisZone);
		return;
	}
	if (!(EffectiveGrant(c, plot) & HousePerm_AddItem)) {
		SendResult(c, Result::OwnerOnly);
		return;
	}
	if (!RuleB(Housing, UpkeepFree) && plot.expired_at) {
		c->Message(Chat::Red, "The upkeep on this property has expired.");
		SendResult(c, Result::Generic);
		return;
	}

	const uint32 serial = ParseKey(body);
	const uint32 re     = ReadU32(body, 0x20);
	const uint32 row_id = ReadU32(body, 0x24);

	PendingPlacement pend;
	PlacedObject     ghost;
	ghost.unassigned = true;
	ghost.x          = c->GetY(); // the actor's order: server y, x, z
	ghost.y          = c->GetX();
	ghost.z          = c->GetZ();
	ghost.heading    = c->GetHeading();

	if (re != 0xFFFFFFFFu && row_id != 0xFFFFFFFFu) {
		// A row of this plot: placed (a move) or stored (out of the shed).
		StoredObject s;
		if (re != plot.id || !LoadObject(row_id, plot.id, s)) {
			SendResult(c, Result::OutOfSync);
			return;
		}
		const EQ::ItemData *item = database.GetItem(s.item_id);
		if (!item || !item->Placeable) {
			SendResult(c, Result::PlaceableOnly);
			return;
		}
		pend.is_move    = true;
		ghost.npc       = s.is_npc != 0;
		if (s.is_npc && s.stored_in == 0) {
			SendNpcItem(c, s); // binds the placement session to the spawn
		}
		pend.object_id  = s.id;
		pend.item_id    = s.item_id;
		pend.actor_tag  = s.actor_tag;
		ghost.scale     = s.scale > 0.0f ? s.scale : 1.0f;
		if (s.stored_in == 0) {
			ghost.native_move = true; // the client hides its own object and drags a copy
			ghost.x       = s.x;
			ghost.y       = s.y;
			ghost.z       = s.z;
			ghost.heading = s.heading;
			ghost.pitch   = s.pitch;
			ghost.roll    = s.roll;
		}
	} else {
		int16 slot = INVALID_INDEX;
		const EQ::ItemInstance *inst = FindBySerial(c, static_cast<int32>(serial), slot);
		if (!inst || !inst->GetItem()) {
			SendResult(c, Result::OutOfSync);
			return;
		}
		if (!inst->GetItem()->Placeable) {
			SendResult(c, Result::PlaceableOnly);
			return;
		}
		if (inst->IsClassBag() && inst->GetTotalItemCount() > 1) {
			SendResult(c, Result::EmptyBagsOnly);
			return;
		}
		if (inst->IsEvolving()) {
			c->Message(Chat::Red, "Evolving items cannot be placed on this server.");
			SendResult(c, Result::Generic);
			return;
		}
		if (c->ShroudRefuseItem(inst)) { // a shroud form's starting items stay with the form (shroud-2)
			SendResult(c, Result::Generic);
			return;
		}
		pend.object_id   = NextObjectId();
		if (!pend.object_id) {
			SendResult(c, Result::Generic);
			return;
		}
		pend.item_serial = inst->GetSerialNumber();
		pend.item_id     = inst->GetID();
		ghost.npc        = NpcTypeForItem(pend.item_id) != 0;
		pend.actor_tag   = ActorTagFor(inst->GetItem(), inst->GetOrnamentationIDFile());
		ghost.scale      = 1.0f;
	}
	pend.key     = ObjectKey(pend.object_id);
	pend.plot_id = plot.id;

	ghost.actor_tag      = pend.actor_tag;
	ghost.key            = pend.key;
	ghost.real_estate_id = plot.id;
	ghost.object_id      = pend.object_id;
	ghost.item_id        = pend.item_id;
	g_pending[c->CharacterID()] = pend;
	SendPlaceReply(c, ghost, plot.id);
	LogInfo("Housing: [{}] placement session key [{}] item [{}] on plot [{}] ({})", c->GetName(), pend.key,
		pend.item_id, plot.id, pend.is_move ? "move" : "new");
}

// 0x711a (96 bytes): the key, +0x20 re, +0x24 item, +0x2c heading, pitch, roll, scale, x, y, z
// (the actor's order). Every answer is 0x1228 {0}, which ends placement mode; a refusal says why
// in chat first.
void Housing::HandlePlaceConfirm(Client *c, const unsigned char *body, uint32 len)
{
	if (!Enabled(c) || !body) {
		return;
	}
	if (len < 0x48) {
		CancelPlacement(c, Result::Generic);
		return;
	}
	char key[17] = {0};
	memcpy(key, body, 16);
	float t[7];
	memcpy(t, body + 0x2C, sizeof(t));

	auto it = g_pending.find(c->CharacterID());
	if (it == g_pending.end() || it->second.key != key) {
		CancelPlacement(c, Result::OutOfSync);
		return;
	}
	const PendingPlacement pend = it->second;
	g_pending.erase(it);

	HousingPlot plot;
	if (!LoadPlotById(pend.plot_id, plot) || plot.owner_type == 0 || !(EffectiveGrant(c, plot) & HousePerm_AddItem)) {
		CancelPlacement(c, Result::OwnerOnly);
		return;
	}

	// Within the lot: t[4] is server y, t[5] server x.
	const PlotVolume v  = VolumeFor(plot);
	if (!PointInVolume(v, t[5], t[4])) {
		CancelPlacement(c, Result::WrongEstate);
		return;
	}

	const float scale = (t[3] > 0.0f && t[3] <= 10.0f) ? t[3] : 1.0f;
	if (pend.is_move) {
		StoredObject before;
		if (!LoadObject(pend.object_id, plot.id, before)) {
			CancelPlacement(c, Result::OutOfSync);
			return;
		}
		auto moved = database.QueryDatabase(fmt::format(
			"UPDATE `house_object` SET `x`={},`y`={},`z`={},`heading`={},`pitch`={},`roll`={},`scale`={},`stored_in`=0 "
			"WHERE `id`={} AND `real_estate_id`={}",
			t[4], t[5], t[6], t[0], t[1], t[2], scale, pend.object_id, plot.id));
		if (!moved.Success()) {
			CancelPlacement(c, Result::Generic);
			return;
		}
		StoredObject now;
		if (LoadObject(pend.object_id, plot.id, now)) {
			if (now.is_npc) {
				if (NPC *n = NpcForObject(now.id)) {
					n->GMMove(now.y, now.x, now.z, now.heading);
				}
				SendNpcItem(nullptr, now);
			}
			BroadcastPlacedObject(ObjectFromRow(now));
		}
		SendResult(c, Result::Success);
		RefreshContent(c, plot.id);
		LogInfo("Housing: [{}] moved object [{}] on plot [{}]", c->GetName(), pend.object_id, plot.id);
		return;
	}

	int16 slot = INVALID_INDEX;
	const EQ::ItemInstance *inst = FindBySerial(c, pend.item_serial, slot);
	if (!inst || inst->GetID() != pend.item_id) {
		CancelPlacement(c, Result::OutOfSync);
		return;
	}
	// The request's checks again: the item may have changed since 0x626e. A bag filled in between
	// would be stored alone and its contents deleted with it (audit housing-8).
	if (inst->IsClassBag() && inst->GetTotalItemCount() > 1) {
		CancelPlacement(c, Result::EmptyBagsOnly);
		return;
	}
	// A shroud form's starting items stay with the form (shroud-2).
	if (inst->IsEvolving() || c->ShroudRefuseItem(inst)) {
		CancelPlacement(c, Result::Generic);
		return;
	}
	const auto *def = FindDefinition(plot.definition_id);
	const auto  all = LoadPlotObjects(plot.id);
	if (def && all.size() >= def->capacity) {
		CancelPlacement(c, Result::Full); // the session is gone: a retry could not confirm
		return;
	}
	const bool one_of_stack = inst->IsStackable() && inst->GetCharges() > 1;
	StoredObject s;
	CaptureItemState(inst, s);
	s.id        = pend.object_id;
	s.plot_id   = plot.id;
	s.charges   = one_of_stack ? 1 : inst->GetCharges();
	s.actor_tag = pend.actor_tag;
	s.heading   = t[0];
	s.pitch     = t[1];
	s.roll      = t[2];
	s.scale     = scale;
	s.x         = t[4];
	s.y         = t[5];
	s.z         = t[6];
	s.placed_by = c->CharacterID();
	s.stored_in = 0;
	s.is_npc    = NpcTypeForItem(s.item_id) != 0 ? 1 : 0;
	// The row first, then the item: a failure between them leaves a copy, never a loss.
	if (!InsertObject(s)) {
		CancelPlacement(c, Result::Generic);
		return;
	}
	ConsumeItem(c, inst, slot, one_of_stack);
	if (s.is_npc) {
		SendNpcItem(nullptr, s);
	}
	BroadcastPlacedObject(ObjectFromRow(s));
	SendResult(c, Result::Success);
	RefreshContent(c, plot.id);
	LogInfo("Housing: [{}] placed item [{}] as object [{}] on plot [{}]", c->GetName(), s.item_id, s.id, plot.id);
}

// 0x3424 (48 bytes): the key, the item index at +0x14, +0x20 re, +0x24 item, +0x28 the quantity,
// +0x2c the destination: 3 the shed (the yard's storage), 2 the closet and 6 the crate (child
// estates, not ported). From the cursor the ids are -1 and the key is the item's serial.
void Housing::HandleItemMove(Client *c, const unsigned char *body, uint32 len)
{
	if (!Enabled(c)) {
		return;
	}
	if (!body || len < 0x30) {
		SendResult(c, Result::Generic);
		return;
	}
	const uint32 serial = ParseKey(body);
	const uint32 re     = ReadU32(body, 0x20);
	const uint32 row_id = ReadU32(body, 0x24);
	const uint32 dest   = ReadU32(body, 0x2C);

	HousingPlot plot;
	if (!StandingPlot(c, plot) || plot.owner_type == 0) {
		SendResult(c, Result::Generic);
		return;
	}
	if (!(EffectiveGrant(c, plot) & HousePerm_MoveItem)) {
		SendResult(c, Result::OwnerOnly);
		return;
	}
	if (dest != 3) {
		SendResult(c, dest == 2 ? Result::WrongEstate : 0x16); // 0x16: 5240 "You must have a moving crate placed"
		return;
	}
	const auto *def = FindDefinition(plot.definition_id);
	if (!def) {
		SendResult(c, Result::Generic);
		return;
	}
	const auto all = LoadPlotObjects(plot.id);

	if (re != 0xFFFFFFFFu && row_id != 0xFFFFFFFFu) {
		StoredObject s;
		if (re != plot.id || !LoadObject(row_id, plot.id, s)) {
			SendResult(c, Result::OutOfSync);
			return;
		}
		if (s.stored_in == dest) {
			SendResult(c, Result::Generic);
			return;
		}
		database.QueryDatabase(fmt::format(
			"UPDATE `house_object` SET `stored_in` = {} WHERE `id` = {} AND `real_estate_id` = {}", dest, s.id, plot.id));
		if (s.stored_in == 0) {
			BroadcastRemoveObject(plot.id, s.id);
		}
		SendResult(c, Result::Success);
		RefreshContent(c, plot.id);
		return;
	}

	int16 slot = INVALID_INDEX;
	const EQ::ItemInstance *inst = FindBySerial(c, static_cast<int32>(serial), slot);
	if (!inst || !inst->GetItem()) {
		SendResult(c, Result::OutOfSync);
		return;
	}
	// The shed holds placeable items only (non-placeable ones go in a house's vault: not ported).
	if (!inst->GetItem()->Placeable) {
		SendResult(c, Result::PlaceableOnly);
		return;
	}
	if (inst->IsClassBag() && inst->GetTotalItemCount() > 1) {
		SendResult(c, Result::EmptyBagsOnly);
		return;
	}
	if (inst->IsEvolving()) {
		c->Message(Chat::Red, "Evolving items cannot be stored on this server.");
		SendResult(c, Result::Generic);
		return;
	}
	if (c->ShroudRefuseItem(inst)) { // a shroud form's starting items stay with the form (shroud-2)
		SendResult(c, Result::Generic);
		return;
	}
	if (all.size() >= def->capacity) {
		SendResult(c, Result::Full);
		return;
	}
	StoredObject s;
	CaptureItemState(inst, s);
	s.id = NextObjectId();
	if (!s.id) {
		SendResult(c, Result::Generic);
		return;
	}
	s.plot_id   = plot.id;
	s.actor_tag = ActorTagFor(inst->GetItem(), inst->GetOrnamentationIDFile());
	s.placed_by = c->CharacterID();
	s.stored_in = static_cast<uint8>(dest);
	const std::string name = inst->GetItem()->Name;
	if (!InsertObject(s)) {
		SendResult(c, Result::Generic);
		return;
	}
	c->DeleteItemInInventory(slot, 0, true); // storage keeps a stack whole
	SendResult(c, Result::Success);
	RefreshContent(c, plot.id);
	c->Message(Chat::Yellow, fmt::format("{} stored in the shed.", name).c_str());
}

// 0x2036: a row back to the player's inventory (key at +0x00, re / item at +0x20 / +0x24).
void Housing::HandleMoveToInventory(Client *c, const unsigned char *body, uint32 len)
{
	if (!Enabled(c)) {
		return;
	}
	if (!body || len < 0x11) {
		SendResult(c, Result::Generic);
		return;
	}
	HousingPlot plot;
	if (!StandingPlot(c, plot) || plot.owner_type == 0) {
		c->Message(Chat::Red, "You are not standing on any real estate.");
		SendResult(c, Result::Generic);
		return;
	}
	uint32 object_id = ParseKey(body);
	if (len >= 0x28 && ReadU32(body, 0x24) != 0xFFFFFFFFu && ReadU32(body, 0x24) != 0) {
		object_id = ReadU32(body, 0x24);
	}
	StoredObject s;
	if (!LoadObject(object_id, plot.id, s)) {
		SendResult(c, Result::OutOfSync);
		return;
	}
	if (!(EffectiveGrant(c, plot) & HousePerm_RemoveItem)) {
		SendResult(c, Result::OwnerOnly);
		return;
	}
	const EQ::ItemData *item = database.GetItem(s.item_id);
	// The item as it would be given back, augments included (audit housing-12): IsDroppable checks the
	// item, its attunement and every augment, as a trade does.
	std::unique_ptr<EQ::ItemInstance> probe(BuildRowItem(s, false));
	if (s.placed_by != c->CharacterID() && (!item || !probe || !probe->IsDroppable(true))) {
		c->Message(Chat::Red, "That item is NO DROP -- only the person who placed it can take it back.");
		SendResult(c, Result::Generic);
		return;
	}
	bool lore_conflict = item && c->CheckLoreConflict(item);
	for (int a = 0; a < 6 && !lore_conflict; ++a) {
		if (s.augs[a]) {
			const EQ::ItemData *aug = database.GetItem(s.augs[a]);
			lore_conflict = aug && c->CheckLoreConflict(aug);
		}
	}
	if (lore_conflict) {
		c->MessageString(Chat::Red, 290); // DUP_LORE
		SendResult(c, Result::Generic);
		return;
	}
	if (item && !item->Stackable && c->GetInv().FindFirstFreeSlotThatFitsItem(item) == INVALID_INDEX) {
		c->Message(Chat::Red, "You have no free inventory space for that -- make room and try again.");
		SendResult(c, Result::Generic);
		return;
	}
	auto pit = g_pending.find(c->CharacterID());
	if (pit != g_pending.end() && pit->second.object_id == s.id) {
		g_pending.erase(pit);
	}

	// The row goes first; if the item cannot be given back, the row is put back.
	auto del = database.QueryDatabase(fmt::format(
		"DELETE FROM `house_object` WHERE `id` = {} AND `real_estate_id` = {}", s.id, plot.id));
	if (!del.Success() || del.RowsAffected() != 1) {
		SendResult(c, Result::OutOfSync);
		return;
	}
	const char *where = "cursor";
	if (!GiveBack(c, s, where)) {
		InsertObject(s);
		c->Message(Chat::Red, "That item could not be returned -- it stays where it was.");
		SendResult(c, Result::Generic);
		return;
	}
	if (s.stored_in == 0) {
		BroadcastRemoveObject(plot.id, s.id);
	}
	SendResult(c, Result::Success);
	RefreshContent(c, plot.id);
	c->Message(Chat::Yellow, fmt::format("Returned to your {}.", where).c_str());
	LogInfo("Housing: [{}] took object [{}] (item [{}]) back from plot [{}]", c->GetName(), s.id, s.item_id, plot.id);
}

// 0x6917 (empty): Store All, every placed item of the plot into the shed.
void Housing::HandleStowPlaced(Client *c, const unsigned char *body, uint32 len)
{
	(void) body;
	(void) len;
	if (!Enabled(c)) {
		return;
	}
	HousingPlot plot;
	if (!StandingPlot(c, plot) || plot.owner_type == 0) {
		SendResult(c, Result::Generic);
		return;
	}
	if (!(EffectiveGrant(c, plot) & HousePerm_MoveItem)) {
		SendResult(c, Result::OwnerOnly);
		return;
	}
	const uint32 stowed = StowAllPlaced(plot);
	SendResult(c, Result::Success);
	RefreshContent(c, plot.id);
	c->Message(Chat::Yellow, fmt::format("Stored {} placed item(s).", stowed).c_str());
}

// 0x21ba (16 bytes): u32 source_re, u32 source_item, u32 target_re, u32 target_item. The "swap
// houses" request: move a placed item from one plot's yard into another plot's yard. The client
// sets its pending latch and waits for a 0x0000 result; nothing else is expected back. Both plots
// must be player-owned and the sender must hold the move-item grant on the source plot; the target
// plot must be owned by the sender too (you cannot dump items into a stranger's yard).
void Housing::HandleSwapHouses(Client *c, const unsigned char *body, uint32 len)
{
	if (!Enabled(c) || !body || len < 24) {
		return;
	}
	// Client layout (encode_re_swap_houses): {-1, 0, placed_re, placed_item, replacement_re, replacement_item},
	// six u32s. The first two are a fixed header; the meaningful fields start at offset 8.
	const uint32 source_re = ReadU32(body, 8);
	const uint32 source_item = ReadU32(body, 12);
	const uint32 target_re = ReadU32(body, 16);
	(void) ReadU32(body, 20); // replacement_item: the move is keyed by source item, so the target id is unused

	HousingPlot source;
	if (!LoadPlotById(source_re, source) || source.owner_type != 4 || source.owner_id != c->CharacterID()) {
		SendResult(c, Result::Generic);
		return;
	}
	HousingPlot target;
	if (!LoadPlotById(target_re, target) || target.owner_type != 4 || target.owner_id != c->CharacterID()) {
		SendResult(c, Result::Generic);
		return;
	}
	if (!(EffectiveGrant(c, source) & HousePerm_MoveItem)) {
		SendResult(c, Result::OwnerOnly);
		return;
	}

	if (source.id == target.id) {
		SendResult(c, Result::Generic);
		return;
	}
	StoredObject moving;
	if (!LoadObject(source_item, source.id, moving)) {
		SendResult(c, Result::OutOfSync);
		return;
	}
	// The target's capacity applies as it does to placing and storing (audit housing-9).
	const auto *target_def = FindDefinition(target.definition_id);
	if (!target_def || LoadPlotObjects(target.id).size() >= target_def->capacity) {
		SendResult(c, Result::Full);
		return;
	}

	// Move the object from the source plot into the target plot's storage. The row keeps its id; its
	// coordinates belong to the source lot (possibly another zone), so it arrives stored (the shed)
	// and is placed from there. Placed, it is taken down here first (audit housing-9).
	auto up = database.QueryDatabase(fmt::format(
		"UPDATE `house_object` SET `real_estate_id` = {}, `stored_in` = 3 WHERE `id` = {} AND `real_estate_id` = {}",
		target.id, source_item, source.id));
	if (!up.Success() || !up.RowsAffected()) {
		SendResult(c, Result::Generic);
		return;
	}
	auto pit = g_pending.find(c->CharacterID());
	if (pit != g_pending.end() && pit->second.object_id == moving.id) {
		g_pending.erase(pit);
	}
	if (moving.stored_in == 0) {
		BroadcastRemoveObject(source.id, source_item); // also despawns an NPC item's NPC
	}
	SendResult(c, Result::Success);
	RefreshContent(c, source.id);
	RefreshContent(c, target.id);
}

// 0x613d (1 byte): u8 pack (1 = pack the crate into storage, 0 = unpack). The "moving crate" toggle.
// The client sets its pending latch and waits for a 0x0000 result; nothing else is expected back.
// Crates (child estates) are not ported (audit housing-10): packing stores every placed object as
// Store All does (each taken down for the zone, its NPC despawned); unpacking is refused, since a
// shed row's coordinates may be stale or zero and it must be placed by hand.
void Housing::HandlePackCrate(Client *c, const unsigned char *body, uint32 len)
{
	if (!Enabled(c) || !body || len < 1) {
		return;
	}
	const bool pack = body[0] != 0;
	HousingPlot plot;
	if (!StandingPlot(c, plot) || plot.owner_type == 0) {
		SendResult(c, Result::Generic);
		return;
	}
	if (!(EffectiveGrant(c, plot) & HousePerm_MoveItem)) {
		SendResult(c, Result::OwnerOnly);
		return;
	}
	if (!pack) {
		c->Message(Chat::Red, "Moving crates are not available yet: place stored items one at a time.");
		SendResult(c, Result::Generic);
		return;
	}
	const uint32 stowed = StowAllPlaced(plot);
	SendResult(c, Result::Success);
	RefreshContent(c, plot.id);
	c->Message(Chat::Yellow, fmt::format("Stored {} placed item(s).", stowed).c_str());
}

// 0x58c7 (8 bytes): u32 re, u32 item, from the object menu's Inspect (type 7) or the items window.
// Answered with the object's item for the inspect window; nothing on a miss (the client sets no
// request latch for it). Any placed or stored object of a plot in this zone, as live shows them to
// visitors.
void Housing::HandleInspect(Client *c, const unsigned char *body, uint32 len)
{
	if (!Enabled(c) || !body || len < 8 || !c->Connected()) {
		return; // the encoder must run now: the packet points at an instance freed below
	}
	const uint32 re        = ReadU32(body, 0);
	const uint32 object_id = ReadU32(body, 4);
	const auto  &plots     = ZonePlots();
	if (std::none_of(plots.begin(), plots.end(), [re](const HousingPlot &p) { return p.id == re; })) {
		return;
	}
	StoredObject s;
	if (!LoadObject(object_id, re, s)) {
		return;
	}
	std::unique_ptr<EQ::ItemInstance> inst(BuildRowItem(s));
	if (!inst) {
		LogError("Housing: object [{}] item [{}] could not be rebuilt for inspect", s.id, s.item_id);
		return;
	}
	auto  out  = new EQApplicationPacket(OP_RealEstateInspect, sizeof(RealEstateInspect_Struct));
	auto *data = reinterpret_cast<RealEstateInspect_Struct *>(out->pBuffer);
	data->slot_id = INVALID_INDEX;
	data->inst    = inst.get();
	c->QueuePacket(out); // encoded now: the instance is freed on return
	safe_delete(out);
}

// =============================================================================================
// Anchors (0x7bb1).
//
// The anchor items (Primary Anchor 52584, Secondary Anchor 52585, Guild Hall Anchor 50874 in stock
// data) are placed like furniture; spell effects 437 and 438 carry the anchor's item id in base
// value 1 (RoF2 H 43.157). The anchor used is the caster's: on a plot the caster owns or, failing
// that, one the caster's guild owns. The RoF2 strings name both cases ("%1 offers ... the real
// estate anchor in %2" / "guild %2's anchor", eqstr 5326-5329, 5443-5446) and the failures
// (5330, 5348, 5447-5453), which is what the checks below send.
//
// 0x7bb1 S->C (client real_estate_packets.cpp:1037): cstr caster, 5 x u32, cstr destination. The
// last u32 is the guild id, 0xffffffff for a personal anchor; the other four are what RoF2's
// handler initialises them to (0, -1, -1, -1: Handle_Opcode_0x7bb1 @0x4b3910), their meaning is not
// established. A yes sends char[64] caster and the 5 u32 back (84 bytes); a no sends nothing.

namespace {

struct AnchorOffer {
	std::string caster;
	uint32      guild_id{0xFFFFFFFFu};
	uint32      zone_id{};
	uint32      instance_id{};
	float       x{}, y{}, z{}, heading{};
	time_t      expires{};
};
thread_local std::map<uint32, AnchorOffer> g_anchor_offers; // by the target's character id

constexpr uint32 kAnchorOfferSeconds = 35;     // the client asks for 30 seconds

struct AnchorSpot {
	StoredObject obj;
	HousingPlot  plot;
	std::string  zone_short;
	uint32       instance_id{};
	bool         guild{};
};

bool FindAnchor(Client *caster, uint32 item_id, AnchorSpot &out)
{
	std::string cols;
	for (const auto &col : Strings::Split(kObjectColumns, ',')) {
		cols += (cols.empty() ? "o." : ",o.") + col;
	}
	const uint32 guild = caster->IsInAGuild() ? caster->GuildID() : 0;
	auto r = database.QueryDatabase(fmt::format(
		"SELECT {}, p.`zone`, n.`instance_id`, p.`owner_type` FROM `house_object` o "
		"JOIN `house_plot` p ON p.`id` = o.`real_estate_id` JOIN `house_neighborhood` n ON n.`id` = p.`neighborhood_id` "
		"WHERE o.`item_id` = {} AND o.`stored_in` = 0 AND ((p.`owner_type` = 4 AND p.`owner_id` = {}) "
		"OR (p.`owner_type` = 8 AND p.`owner_id` = {} AND {} <> 0)) ORDER BY p.`owner_type`, o.`id` LIMIT 1",
		cols, item_id, caster->CharacterID(), guild, guild));
	if (!r.Success() || !r.RowCount()) {
		return false;
	}
	auto row = r.begin();
	ParseObject(row, out.obj);
	out.zone_short  = Col(row, 27);
	out.instance_id = ColU32(row, 28);
	out.guild       = ColU32(row, 29) == 8;
	return LoadPlotById(out.obj.plot_id, out.plot);
}

} // namespace

void Housing::CastAnchor(Mob *caster, Client *target, uint32 anchor_item_id)
{
	if (!target || !caster || !caster->IsClient() || !Enabled(target) || !anchor_item_id) {
		return;
	}
	Client     *cc      = caster->CastToClient();
	const bool  self    = cc == target;
	const char *by      = cc->GetCleanName();

	AnchorSpot spot;
	if (!FindAnchor(cc, anchor_item_id, spot)) {
		cc->MessageString(Chat::SpellFailure, 5448);
		if (!self) {
			target->MessageString(Chat::SpellFailure, 5453, by);
		}
		return;
	}
	const std::string where = spot.plot.address;
	if (!RuleB(Housing, UpkeepFree) && spot.plot.expired_at) {
		cc->MessageString(Chat::SpellFailure, 5450, where.c_str());
		if (!self) {
			target->MessageString(Chat::SpellFailure, 5348, by, where.c_str());
		}
		return;
	}
	if (!(EffectiveGrant(target, spot.plot) & HousePerm_Enter)) {
		cc->MessageString(Chat::SpellFailure, 5451, where.c_str());
		if (!self) {
			target->MessageString(Chat::SpellFailure, 5330, by, where.c_str());
		}
		return;
	}
	const uint32 zone_id = ZoneID(spot.zone_short.c_str());
	if (!zone_id) {
		return;
	}

	AnchorOffer offer;
	offer.caster      = by;
	offer.guild_id    = spot.guild ? spot.plot.owner_id : 0xFFFFFFFFu;
	offer.zone_id     = zone_id;
	offer.instance_id = spot.instance_id;
	offer.x           = spot.obj.y; // the row is in the client's order: server y, x
	offer.y           = spot.obj.x;
	offer.z           = spot.obj.z;
	offer.heading     = spot.obj.heading;
	offer.expires     = time(nullptr) + kAnchorOfferSeconds;
	g_anchor_offers[target->CharacterID()] = offer;

	// Client game_connection_real_estate.cpp:58: a guild anchor names the guild, a personal one the place.
	std::string destination = spot.plot.address;
	if (spot.guild) {
		const char *g = guild_mgr.GetGuildName(spot.plot.owner_id);
		destination   = g ? g : "";
	}
	std::vector<uint8> b;
	PutCString(b, offer.caster, 63);
	PutU32(b, 0);
	PutU32(b, 0xFFFFFFFFu);
	PutU32(b, 0xFFFFFFFFu);
	PutU32(b, 0xFFFFFFFFu);
	PutU32(b, offer.guild_id);
	PutCString(b, destination, 255);
	Queue(target, OP_RealEstateAnchorOffer, b);
	LogInfo("Housing: [{}] offered [{}] the anchor (item [{}], object [{}]) on plot [{}]", by, target->GetName(),
		anchor_item_id, spot.obj.id, spot.plot.id);
}

void Housing::HandleAnchorAccept(Client *c, const unsigned char *body, uint32 len)
{
	if (!Enabled(c) || !body || len < 64 + 20) {
		return;
	}
	auto it = g_anchor_offers.find(c->CharacterID());
	if (it == g_anchor_offers.end()) {
		return;
	}
	const AnchorOffer offer = it->second;
	g_anchor_offers.erase(it);
	const std::string caster = ReadFixedString(body, 0, 64);
	if (offer.expires < time(nullptr) || strcasecmp(caster.c_str(), offer.caster.c_str()) != 0 ||
	    ReadU32(body, 64 + 16) != offer.guild_id) {
		return;
	}
	c->MovePC(offer.zone_id, offer.instance_id, offer.x, offer.y, offer.z, offer.heading);
}

// =============================================================================================
// Guild neighborhoods (0x1d3c).
//
// A guild neighborhood is a copy of a template neighborhood's plots in a permanent, global instance
// of its zone, owned by the guild (house_neighborhood.owner_type 8): only members may buy or receive
// its plots (eqstr 5317 / 5318). It is made by clicking a writ listed in `house_neighborhood_writ`
// (stock data has "Guild Writ of the Sunrise" 52656, lore "Neighborhood ownership writ"); everyone of
// the guild then gets 0x1d3c (eqstr 5320). The table ships empty.

bool Housing::HandleWritClick(Client *c, const EQ::ItemInstance *inst, int16 slot)
{
	if (!c || !inst || !RuleB(Housing, EnableHousing)) {
		return false;
	}
	auto w = database.QueryDatabase(fmt::format(
		"SELECT w.`template_neighborhood_id`, n.`name`, n.`zone`, n.`instance_id` FROM `house_neighborhood_writ` w "
		"JOIN `house_neighborhood` n ON n.`id` = w.`template_neighborhood_id` WHERE w.`item_id` = {} LIMIT 1",
		inst->GetID()));
	if (!w.Success() || !w.RowCount()) {
		return false;
	}
	auto         row           = w.begin();
	const uint32 template_id   = ColU32(row, 0);
	const std::string tmpl     = Col(row, 1);
	const std::string zone_s   = Col(row, 2);
	const uint32 tmpl_instance = ColU32(row, 3);

	if (!c->IsInAGuild()) {
		c->Message(Chat::Red, "You must be in a guild to use a guild neighborhood writ.");
		return true;
	}
	const uint32 guild = c->GuildID();
	if (!guild_mgr.CheckPermission(guild, c->GuildRank(), GUILD_ACTION_REAL_ESTATE_GUILD_PLOT_BUY)) {
		c->Message(Chat::Red, "Your guild rank does not allow you to create a guild neighborhood.");
		return true;
	}
	auto have = database.QueryDatabase(fmt::format(
		"SELECT 1 FROM `house_neighborhood` WHERE `owner_type` = 8 AND `owner_id` = {} LIMIT 1", guild));
	if (have.Success() && have.RowCount()) {
		c->Message(Chat::Red, "Your guild already has a neighborhood.");
		return true;
	}
	const uint32 zone_id = ZoneID(zone_s.c_str());
	if (!zone_id) {
		LogError("Housing: writ [{}] names neighborhood [{}] in unknown zone [{}]", inst->GetID(), template_id, zone_s);
		c->Message(Chat::Red, "That writ cannot be used on this server.");
		return true;
	}

	uint16 instance_id = 0;
	const uint32 version = tmpl_instance ? database.GetInstanceVersion(static_cast<uint16>(tmpl_instance)) : 0;
	if (!database.GetUnusedInstanceID(instance_id) || !database.CreateInstance(instance_id, zone_id, version, 0)) {
		c->Message(Chat::Red, "A neighborhood could not be created right now. Please try again later.");
		return true;
	}
	database.QueryDatabase(fmt::format(
		"UPDATE `instance_list` SET `is_global` = 1, `never_expires` = 1, `notes` = 'guild neighborhood {}' WHERE `id` = {}",
		guild, instance_id));

	const char       *gname = guild_mgr.GetGuildName(guild);
	const std::string name  = fmt::format("{} ({})", tmpl, gname ? gname : "").substr(0, 63);
	auto ins = database.QueryDatabase(fmt::format(
		"INSERT INTO `house_neighborhood` (`name`, `zone`, `instance_id`, `owner_type`, `owner_id`) "
		"VALUES ('{}', '{}', {}, 8, {})", Strings::Escape(name), Strings::Escape(zone_s), instance_id, guild));
	if (!ins.Success() || !ins.LastInsertedID()) {
		database.DeleteInstance(instance_id);
		c->Message(Chat::Red, "A neighborhood could not be created right now. Please try again later.");
		return true;
	}
	const uint32 hood = static_cast<uint32>(ins.LastInsertedID());
	database.QueryDatabase(fmt::format(
		"INSERT INTO `house_plot` (`parent_id`, `neighborhood_id`, `zone`, `door_id`, `definition_id`, `address`, "
		"`x`, `y`, `z`, `heading`, `icon`) SELECT 0, {}, `zone`, `door_id`, `definition_id`, `address`, `x`, `y`, `z`, "
		"`heading`, `icon` FROM `house_plot` WHERE `neighborhood_id` = {} AND `parent_id` = 0", hood, template_id));

	c->DeleteItemInInventory(slot, 1, true);
	GuildWar::BroadcastNeighborhoodCreated(guild, c->GetCleanName(), name);
	LogInfo("Housing: [{}] created guild neighborhood [{}] '{}' for guild [{}] (instance [{}] of [{}], template [{}])",
		c->GetName(), hood, name, guild, instance_id, zone_s, template_id);
	return true;
}

// ---------------------------------------------------------------------------------------------
// Zone state (docs/server/zone-state.md 2.5, slice S5-10): this zone's housing state as records and back. The
// catalog, the plot list, the NPC item table and the neighborhood caches are not carried: they are read again from
// the database when next asked for.

namespace hs::zone_state {

void GatherHousing(SystemsState &out)
{
	const uint32 now = Timer::GetCurrentTime();
	for (const auto &[object_id, entity_id] : g_npc_spawns) {
		out.housing_npcs[object_id] = HousingNpcRecord{entity_id, MobUid(entity_id)};
	}
	for (const auto &[plot_id, t] : g_pending_transfers) {
		out.housing_transfers[plot_id] = HousingTransferRecord{t.recipient, t.offerer, RemainingMs(t.expires_ms, now)};
	}
	for (const auto &[cid, o] : g_occupancy) {
		out.housing_occupancy[cid] = HousingOccupancyRecord{o.plot_id, o.inside, o.may_enter};
	}
	for (const auto &[cid, at] : g_last_travel_ms) {
		out.housing_travel[cid] = now - at;
	}
	for (const auto &[cid, plots] : g_feeds_sent) {
		out.housing_feeds[cid].plots = plots;
	}
	for (const auto &[cid, p] : g_pending) {
		HousingPlacementRecord r;
		r.key         = p.key;
		r.object_id   = p.object_id;
		r.plot_id     = p.plot_id;
		r.is_move     = p.is_move;
		r.item_serial = p.item_serial;
		r.item_id     = p.item_id;
		r.actor_tag   = p.actor_tag;
		out.housing_placements[cid] = r;
	}
	for (const auto &[cid, a] : g_anchor_offers) {
		HousingAnchorRecord r;
		r.caster      = a.caster;
		r.guild_id    = a.guild_id;
		r.zone_id     = a.zone_id;
		r.instance_id = a.instance_id;
		r.x           = a.x;
		r.y           = a.y;
		r.z           = a.z;
		r.heading     = a.heading;
		r.expires     = static_cast<int64>(a.expires);
		out.housing_anchors[cid] = r;
	}
}

void ApplyHousing(const SystemsState &in, Notes &notes)
{
	const uint32 now = Timer::GetCurrentTime();

	// NPC spawns: the saved NPC by its uid. A saved entity id is never written as it is (it means nothing in this
	// process, and a uid of 0 means it named no NPC even when saved): an entry whose NPC is not here keeps this zone's
	// own entry for that object, if it has one (it spawned the NPC itself), and otherwise names no NPC, so EnsureNpc
	// spawns it again. An entry of this zone the state does not have stays.
	for (const auto &[object_id, r] : in.housing_npcs) {
		Mob *m = ResolveMob(r.entity_id, r.entity_uid);
		switch (DecideSavedRef(m != nullptr, g_npc_spawns.count(object_id) != 0)) {
			case SavedRef::Resolved:
				g_npc_spawns[object_id] = m->GetID();
				continue;
			case SavedRef::KeepOwn:
			case SavedRef::Detach:
				break;
		}
		if (r.entity_uid != 0) {
			notes.push_back(fmt::format("housing NPC of object {} (uid {:#x}) is not in this zone{}", object_id,
				r.entity_uid, g_npc_spawns.count(object_id) ? ": the zone's own spawn stays" : ""));
		}
	}

	g_pending_transfers.clear();
	for (const auto &[plot_id, r] : in.housing_transfers) {
		g_pending_transfers[plot_id] = PendingTransfer{r.recipient, r.offerer, DeadlineFromRemaining(r.remaining_ms, now)};
	}
	g_occupancy.clear();
	for (const auto &[cid, r] : in.housing_occupancy) {
		g_occupancy[cid] = Occupancy{r.plot_id, r.inside, r.may_enter};
	}
	g_last_travel_ms.clear();
	for (const auto &[cid, age] : in.housing_travel) {
		g_last_travel_ms[cid] = now - age; // modulo 2^32: the cooldown check subtracts it back
	}
	g_feeds_sent.clear();
	for (const auto &[cid, r] : in.housing_feeds) {
		g_feeds_sent[cid] = r.plots;
	}
	g_pending.clear();
	for (const auto &[cid, r] : in.housing_placements) {
		PendingPlacement p;
		p.key         = r.key;
		p.object_id   = r.object_id;
		p.plot_id     = r.plot_id;
		p.is_move     = r.is_move;
		p.item_serial = r.item_serial;
		p.item_id     = r.item_id;
		p.actor_tag   = r.actor_tag;
		g_pending[cid] = p;
	}
	g_anchor_offers.clear();
	for (const auto &[cid, r] : in.housing_anchors) {
		AnchorOffer a;
		a.caster      = r.caster;
		a.guild_id    = r.guild_id;
		a.zone_id     = r.zone_id;
		a.instance_id = r.instance_id;
		a.x           = r.x;
		a.y           = r.y;
		a.z           = r.z;
		a.heading     = r.heading;
		a.expires     = static_cast<time_t>(r.expires);
		g_anchor_offers[cid] = a;
	}
}

} // namespace hs::zone_state
