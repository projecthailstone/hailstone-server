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
#include "zone/zone_content_registry.h"

#include "common/content_aa.h"
#include "common/content_acks.h"
#include "common/content_feed.h"
#include "common/content_registry.h"
#include "common/eqemu_logsys.h"
#include "common/hailstone_protocol.h"
#include "common/item_refresh.h"
#include "common/retired_spells.h"
#include "common/rulesys.h"
#include "common/servertalk.h"
#include "common/spdat.h"
#include "common/strings.h"
#include "zone/aa_build.h"
#include "zone/client.h"
#include "zone/entity.h"
#include "zone/bot.h"
#include "zone/merc.h"
#include "zone/mob.h"
#include "zone/npc.h"
#include "zone/object.h"
#include "zone/worldserver.h"
#include "zone/zone.h"

#include <algorithm>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "zone/zone_globals.h"

namespace ZoneContentRegistry {

namespace {

hs::content::ZoneSwap& Swap()
{
	// per zone thread: the registry keeps each thread's pins (H5-2), so each zone swaps on its own (H5-3b)
	thread_local static hs::content::ZoneSwap swap(hs::content::Registry::Instance());
	return swap;
}

uint64 RetryMs()
{
	return static_cast<uint64>(std::max(1, RuleI(Content, ZoneRetrySeconds))) * 1000;
}

void SendTaken(uint64 set, uint32 version, bool ok, const std::string& reason)
{
	ServerPacket pack(ServerOP_HailstoneContentTaken, sizeof(ServerHailstoneContentTaken_Struct));
	auto s     = reinterpret_cast<ServerHailstoneContentTaken_Struct *>(pack.pBuffer);
	s->set_id  = set;
	s->version = version;
	s->ok      = ok ? 1 : 0;
	strn0cpy(s->reason, reason.c_str(), sizeof(s->reason));
	// the segments this zone plays by: world counts it current only at the ones it named
	if (const auto reg = hs::content::Registry::Instance().Current(); reg && reg->BuildHash() != 0) {
		s->registry_set     = reg->SetId();
		s->registry_version = reg->Number();
		s->build_hash       = reg->BuildHash();
	}
	worldserver.SendPacket(&pack);
}

// A prepare that failed: the zone stays where it is, world hears ok 0, and Swap tries again after the retry time.
void PrepareFailed()
{
	const auto& swap = Swap();
	LogError(
		"Content registry: version [{}] not taken, this zone stays on version [{}]: {} (trying again in [{}] s)",
		swap.Pending().version,
		ZoneContentFeed::Version(),
		swap.Error(),
		RuleI(Content, ZoneRetrySeconds)
	);
	SendTaken(ZoneContentFeed::SetId(), ZoneContentFeed::Version(), false, swap.Error());
}

// Running buffs keep the spell data they were cast with (content-registry.md 9.2, slice R7; the owner's option A).
// Every running buff of every mob in the zone, for the retired spell table's swap and sweep.
void EachBuff(const hs::content::RetiredSpells::BuffVisitor& visit)
{
	for (const auto& [id, mob] : entity_list.GetMobList()) {
		if (!mob) {
			continue;
		}
		auto      buffs = mob->GetBuffs();
		const int slots = mob->GetMaxTotalSlots();
		if (!buffs || slots <= 0) {
			continue;
		}
		for (int i = 0; i < slots; ++i) {
			// not IsValidSpell: that reads the new version, and a buff's spell is kept even if the new one lacks it
			if (buffs[i].spellid > 0 && buffs[i].spellid != SPELL_UNKNOWN) {
				visit(buffs[i].spellid, buffs[i].spell_version);
			}
		}
	}
}

// At a registry swap: pins the running buffs and keeps the outgoing record of each changed spell a buff still reads.
// Nothing is recalculated: every buff reads the data it had before the swap (BuffSpell, zone/common.h).
size_t KeepBuffSpells(const hs::content::ZoneSwap::Swapped& swapped)
{
	static const std::unordered_set<uint32> none;
	auto& retired = hs::content::RetiredSpells::Zone();
	if (!swapped.outgoing) { // no version before this one: nothing ran on older data
		return retired.Swap(none, false, {}, EachBuff);
	}
	const auto& old = *swapped.outgoing;
	return retired.Swap(
		swapped.changed_spells,
		swapped.all_spells,
		[&old](int32 spell_id) -> const SPDat_Spell_Struct& { return old.Spell(spell_id); },
		EachBuff
	);
}

// Once a minute: drop the kept records no running buff reads any more.
void SweepBuffSpells()
{
	constexpr uint64 kSweepMs = 60 * 1000;
	thread_local static uint64 next = 0; // per zone thread (H5-3b)
	const uint64     now      = hs::content::SteadyMs();
	if (now < next) {
		return;
	}
	next = now + kSweepMs;
	auto& retired = hs::content::RetiredSpells::Zone();
	if (retired.Count() == 0) {
		return;
	}
	if (const size_t dropped = retired.Sweep(EachBuff); dropped > 0) {
		LogInfo("Content registry: dropped [{}] kept spell records no running buff reads ([{}] kept)", dropped, retired.Count());
	}
}

// Items in play follow the change (content-registry.md 9.1, slice R4) ------------------------------------------------

// The packets each client is owed, by character id; the entity id guards against a character that left and came back
// as another client in this zone (its inventory came from the database at the new data, so its queue is dropped).
struct OwedPackets {
	uint16                          entity_id = 0;
	hs::content::ClientContentQueue queue;
};

std::unordered_map<uint32, OwedPackets>& Owed()
{
	thread_local static std::unordered_map<uint32, OwedPackets> owed; // per zone thread (H5-3b)
	return owed;
}

const EQ::ItemData* ServedItem(uint32 id)
{
	return hs::content::Now().Item(id);
}

// An open trade holding a changed item is cancelled on both sides, as if each player had cancelled it: each gets its
// own items and coin back (with their packets) and its trade window closed.
void CancelTrade(Client* c, std::unordered_set<Client*>& done)
{
	if (!c || done.count(c) || !c->trade || c->trade->state == TradeNone) {
		return;
	}
	Mob* with = c->trade->With();
	const auto end = [&done](Client* who) {
		done.insert(who);
		who->Message(Chat::Red, "The trade was cancelled: an item in it was changed by the server. Your items are back.");
		EQApplicationPacket cancel(OP_CancelTrade, sizeof(CancelTrade_Struct));
		auto ct    = reinterpret_cast<CancelTrade_Struct *>(cancel.pBuffer);
		ct->fromid = who->GetID(); // the window closes as a cancel of our own
		ct->action = 0;
		who->QueuePacket(&cancel);
		who->FinishTrade(who); // gives this side's trade slots and coin back
		who->trade->Reset();
		EQApplicationPacket end1(OP_FinishWindow, 0);
		who->QueuePacket(&end1);
		EQApplicationPacket end2(OP_FinishWindow2, 0);
		who->QueuePacket(&end2);
	};
	end(c);
	if (with && with->IsClient()) {
		auto other = with->CastToClient();
		if (!done.count(other) && other->trade && other->trade->state != TradeNone) {
			end(other);
		}
	}
}

struct ItemsFollowed {
	size_t clients = 0, instances = 0, packets = 0, cursor_queued = 0, trades = 0, bots = 0, npcs = 0, objects = 0;
};

ItemsFollowed FollowItems(const std::unordered_set<uint32>& changed, bool all)
{
	ItemsFollowed               out;
	const hs::content::ItemChange change{&changed, all};
	const hs::content::ItemLookup lookup = ServedItem;

	std::vector<Client*>        trading;
	std::unordered_set<Client*> touched;
	for (const auto& [id, c] : entity_list.GetClientList()) {
		if (!c) {
			continue;
		}
		const auto r = hs::content::RefreshInventory(c->GetInv(), change, lookup);
		if (r.trade) {
			trading.push_back(c);
		}
		if (r.refreshed == 0) {
			continue;
		}
		touched.insert(c);
		++out.clients;
		out.instances += r.refreshed;
		out.cursor_queued += r.cursor_queued;
		if (!r.slots.empty()) {
			auto& owed = Owed()[c->CharacterID()];
			if (owed.entity_id != c->GetID()) {
				owed.queue.Clear();
				owed.entity_id = c->GetID();
			}
			owed.queue.AddSlots(r.slots);
			out.packets += r.slots.size();
		}
	}

	std::unordered_set<Client*> cancelled;
	for (auto c : trading) {
		const bool open = !cancelled.count(c) && c->trade && c->trade->state != TradeNone;
		CancelTrade(c, cancelled);
		out.trades += open ? 1 : 0;
	}

	// bonuses and bars once per client, after the trades gave their items back
	for (const auto& [id, c] : entity_list.GetClientList()) {
		if (!c || (!touched.count(c) && !cancelled.count(c))) {
			continue;
		}
		c->CalcBonuses();
		c->SendHPUpdate();
		c->SendManaUpdate();
		c->SendEnduranceUpdate();
	}

	for (const auto& [id, b] : entity_list.GetBotList()) {
		if (!b) {
			continue;
		}
		const auto r = hs::content::RefreshInventory(b->GetInv(), change, lookup);
		if (r.refreshed == 0) {
			continue;
		}
		b->CalcBonuses();
		b->SendHPUpdate();
		++out.bots;
		out.instances += r.refreshed;
	}

	// NPCs and pets read their loot's data from the registry: only their bonuses need recalculating
	for (const auto& [id, n] : entity_list.GetNPCList()) {
		if (!n) {
			continue;
		}
		bool hit = false;
		for (const auto* l : n->GetLootItems()) {
			if (l && (change.Names(l->item_id) || change.Names(l->aug_1) || change.Names(l->aug_2) ||
				change.Names(l->aug_3) || change.Names(l->aug_4) || change.Names(l->aug_5) ||
				change.Names(l->aug_6))) {
				hit = true;
				break;
			}
		}
		if (hit) {
			n->CalcBonuses();
			n->SendHPUpdate();
			++out.npcs;
		}
	}

	// ground objects keep a private copy; the client hears nothing (it shows the object's model)
	for (const auto& [id, o] : entity_list.GetObjectList()) {
		if (!o) {
			continue;
		}
		const size_t n = hs::content::RefreshTree(o->GetItemInstance(), change, lookup);
		if (n > 0) {
			++out.objects;
			out.instances += n;
		}
	}
	return out;
}

// AAs follow the change (content-registry.md 9.3, slice R5) -------------------------------------------------------

// The AA maps of the prepared registry version, built at the prepare (between ticks, off the game state) when its AA
// rows differ from the current version's, with the abilities that changed. Taken at the swap when it is still for the
// version swapped in; otherwise (a retry prepared and swapped in one go) the swap diffs and builds itself.
struct AaStage {
	bool                ready   = false;
	uint64              set_id  = 0;
	uint32              version = 0;
	uint64              build   = 0;
	std::vector<uint32> changed;
	bool                reset   = false; // the AA table is cleared and resent in full (AaNeedsTableReset)
	bool                built   = false;
	AA::AbilityMap      abilities;
	AA::RankMap         ranks;
};

AaStage& Stage()
{
	thread_local static AaStage stage; // per zone thread (H5-3b)
	return stage;
}

const hs::content::AaData& NoAa()
{
	static const hs::content::AaData none;
	return none;
}

void StageAa()
{
	auto& stage = Stage();
	stage       = AaStage{};
	auto& reg   = hs::content::Registry::Instance();
	if (!reg.HasPrepared()) {
		return;
	}
	const auto next = reg.Prepared();
	const auto cur  = reg.Current();
	if (!next) {
		return;
	}
	stage.set_id  = next->SetId();
	stage.version = next->Number();
	stage.build   = next->BuildHash();
	stage.changed = hs::content::AaChangedAbilities(cur ? cur->Aa() : NoAa(), next->Aa());
	if (!stage.changed.empty()) {
		stage.reset = hs::content::AaNeedsTableReset(cur ? cur->Aa() : NoAa(), next->Aa());
		std::string error;
		stage.built = AA::BuildAlternateAdvancement(next->Aa(), stage.abilities, stage.ranks, &error);
		if (!stage.built) {
			LogError("Content registry: the AA rows of registry version [{}] build no AA maps: {}", stage.version, error);
		}
	}
	stage.ready = true;
}

struct AaSwapped {
	std::vector<uint32> changed;
	bool                reset = false; // clients with HAILSTONE_CAP_LIVE_TABLES get the table cleared and resent
};

// At the swap: the zone's maps replaced when AAs changed; the abilities that did. When the new rows build no maps
// (CheckAa refuses such an apply, so this is a guard) the zone keeps the maps it has and nothing is resent: players
// keep their AAs until rows that build are applied.
AaSwapped SwapAa(const hs::content::Pin& outgoing)
{
	auto&       stage = Stage();
	const auto& now   = hs::content::Now();
	AaSwapped   out;
	auto&       changed = out.changed;
	if (stage.ready && stage.set_id == now.SetId() && stage.version == now.Number() && stage.build == now.BuildHash()) {
		changed   = std::move(stage.changed);
		out.reset = stage.reset;
		if (!changed.empty() && !stage.built) {
			LogError(
				"Content registry: registry version [{}] changed [{}] AA abilities but its rows build no AA maps: the zone keeps its old ones",
				now.Number(),
				changed.size()
			);
			changed.clear();
		}
		else if (!changed.empty() && zone) {
			zone->SetAlternateAdvancement(std::move(stage.abilities), std::move(stage.ranks));
		}
	}
	else {
		changed = hs::content::AaChangedAbilities(outgoing ? outgoing->Aa() : NoAa(), now.Aa());
		if (!changed.empty()) {
			out.reset = hs::content::AaNeedsTableReset(outgoing ? outgoing->Aa() : NoAa(), now.Aa());
		}
		if (!changed.empty() && zone) {
			AA::AbilityMap abilities;
			AA::RankMap    ranks;
			std::string    error;
			if (AA::BuildAlternateAdvancement(now.Aa(), abilities, ranks, &error)) {
				zone->SetAlternateAdvancement(std::move(abilities), std::move(ranks));
			}
			else {
				LogError(
					"Content registry: the AA rows of registry version [{}] build no AA maps ({}): the zone keeps its old ones",
					now.Number(),
					error
				);
				changed.clear();
			}
		}
	}
	stage = AaStage{};
	if (changed.empty()) {
		out.reset = false;
	}
	return out;
}

struct AaFollowed {
	size_t clients = 0, bots = 0, resets = 0;
};

// Every ability the zone has now, ascending: what a client whose table is reset is sent.
std::vector<uint32> ZoneAbilities()
{
	std::vector<uint32> out;
	if (!zone) {
		return out;
	}
	out.reserve(zone->aa_abilities.size());
	for (const auto& [id, a] : zone->aa_abilities) {
		out.push_back(static_cast<uint32>(id));
	}
	std::sort(out.begin(), out.end());
	return out;
}

// The content version below which a client that zones in may hold a stale AA table (hs::content::AaZoneInNeedsReset):
// the one at which this zone last reset AA tables, or the first it played by. Kept per set.
struct AaResetFloor {
	uint64 set   = 0;
	uint32 first = 0;
	uint32 reset = 0;
	uint32 Floor() const { return std::max(first, reset); }
};

AaResetFloor& ResetFloor()
{
	thread_local static AaResetFloor f; // per zone thread (H5-3b)
	return f;
}

// Called every tick and after the zone took a version: starts the floor at the first version of a set.
void NoteVersion()
{
	auto&        f       = ResetFloor();
	const uint32 version = ZoneContentFeed::Version();
	if (version == 0) {
		return;
	}
	if (f.first == 0 || f.set != ZoneContentFeed::SetId()) {
		f = AaResetFloor{ZoneContentFeed::SetId(), version, 0};
	}
}

// Every client's bonuses and bars, and the changed abilities queued for it (then its points and exp bar once); bots'
// bonuses. A cost change refunds and charges nothing (9.3); an owned rank of a disabled ability stays owned and gives
// no bonus (CalcAABonuses finds no ability for it). When a row a client holds can no longer be replaced (`reset`, slice
// R5b) a client with HAILSTONE_CAP_LIVE_TABLES is queued the reset and the whole table instead; any other client the
// changed abilities, as before (a hidden rank stays in its window until it logs in again).
AaFollowed FollowAa(const AaSwapped& aa)
{
	AaFollowed                out;
	const auto&               changed = aa.changed;
	std::vector<uint32>       all;
	if (aa.reset) {
		all = ZoneAbilities();
	}
	for (const auto& [id, c] : entity_list.GetClientList()) {
		if (!c) {
			continue;
		}
		c->CalcBonuses();
		c->SendHPUpdate();
		c->SendManaUpdate();
		c->SendEnduranceUpdate();
		auto& owed = Owed()[c->CharacterID()];
		if (owed.entity_id != c->GetID()) {
			owed.queue.Clear();
			owed.entity_id = c->GetID();
		}
		if (aa.reset && c->HasHailstoneCap(HAILSTONE_CAP_LIVE_TABLES)) {
			owed.queue.AddTableReset(all);
			++out.resets;
		}
		else {
			owed.queue.AddAbilities(changed);
		}
		++out.clients;
	}
	for (const auto& [id, b] : entity_list.GetBotList()) {
		if (!b) {
			continue;
		}
		b->CalcBonuses();
		b->SendHPUpdate();
		++out.bots;
	}
	return out;
}

// Every tick: each client gets at most Content:ItemRefreshPerTick of the packets it is owed (an AA ability counts as
// one: its one or two OP_SendAATable rows). The slot is read again when its packet goes, so what is sent is what the
// server holds then (a slot emptied since is skipped); an ability is sent as the zone has it then.
void SendOwedPackets()
{
	auto& owed = Owed();
	if (owed.empty()) {
		return;
	}
	const size_t budget = static_cast<size_t>(std::max(1, RuleI(Content, ItemRefreshPerTick)));
	for (auto it = owed.begin(); it != owed.end();) {
		Client* c = entity_list.GetClientByCharID(it->first);
		if (!c || c->GetID() != it->second.entity_id) {
			it = owed.erase(it);
			continue;
		}
		if (!c->Connected() || !c->ClientFinishedLoading()) {
			++it; // still zoning in: its packets wait
			continue;
		}
		using Kind = hs::content::ClientContentQueue::Kind;
		for (const auto& e : it->second.queue.Take(budget)) {
			switch (e.kind) {
			case Kind::ItemSlot: {
				const auto slot = static_cast<int16>(e.id);
				if (const auto* inst = c->GetInv().GetItem(slot)) {
					c->SendItemPacket(slot, inst, ItemPacketTrade);
				}
				break;
			}
			case Kind::AaAbility:
				c->SendAlternateAdvancementAbility(e.id);
				break;
			case Kind::AaPoints:
				c->SendAlternateAdvancementPoints();
				c->SendAlternateAdvancementStats();
				break;
			case Kind::AaReset:
				ZoneContentFeed::SendReset(c, HAILSTONE_CONTENT_RESET_AA);
				break;
			}
		}
		if (it->second.queue.Empty()) {
			it = owed.erase(it);
		}
		else {
			++it;
		}
	}
}

} // namespace

void Offer(const ZoneContentFeed::VersionNotice& notice)
{
	if (!Swap().Offer(notice, ZoneContentFeed::Version(), hs::content::SteadyMs(), RetryMs())) {
		Stage() = AaStage{};
		PrepareFailed();
		return;
	}
	StageAa();
}

void SwapIfPrepared()
{
	NoteVersion();
	SendOwedPackets();
	SweepBuffSpells();

	bool retry_failed = false;
	auto swapped      = Swap().Swap(ZoneContentFeed::Version(), hs::content::SteadyMs(), RetryMs(), &retry_failed);
	if (retry_failed) {
		PrepareFailed();
	}
	if (!swapped) {
		return;
	}

	const auto&  notice  = swapped->notice;
	// first, before any hook can recalculate bonuses: running buffs keep the records they had
	const size_t kept    = swapped->registry_swapped ? KeepBuffSpells(*swapped) : 0;
	const uint32 domains = ZoneContentFeed::Take(notice);
	const bool   items   = swapped->all_items || !swapped->changed_items.empty();
	const auto   held    = (swapped->registry_swapped && items) ? FollowItems(swapped->changed_items, swapped->all_items) : ItemsFollowed{};
	const auto   aa      = swapped->registry_swapped ? SwapAa(swapped->outgoing) : AaSwapped{};
	const auto   aa_held = aa.changed.empty() ? AaFollowed{} : FollowAa(aa);
	NoteVersion();
	if (aa.reset) {
		ResetFloor().reset = ZoneContentFeed::Version(); // a client between zones now is reset where it lands
	}

	if (swapped->registry_swapped) {
		const auto& v = hs::content::Now();
		LogInfo(
			"Content registry: took registry version [{}] (set [{}] build [{}]) at content version [{}]: [{}] spells changed, [{}] spell records kept for running buffs ([{}] in all), domains [{:#x}]",
			v.Number(),
			hs::content::Hex16(v.SetId()),
			hs::content::Hex16(v.BuildHash()),
			notice.version,
			swapped->all_spells ? std::string("all") : std::to_string(swapped->changed_spells.size()),
			kept,
			hs::content::RetiredSpells::Zone().Count(),
			domains
		);
		if (!aa.changed.empty()) {
			LogInfo(
				"Content registry: [{}] AA abilities changed: [{}] ranks now, [{}] clients' bonuses recalculated and the abilities queued ([{}] AA tables reset{}), [{}] bots",
				aa.changed.size(),
				zone ? zone->aa_ranks.size() : 0,
				aa_held.clients,
				aa_held.resets,
				aa.reset ? "" : ", none needed",
				aa_held.bots
			);
		}
		if (items) {
			LogInfo(
				"Content registry: [{}] items changed: [{}] instances refreshed for [{}] clients ([{}] packets queued, [{}] behind cursors), [{}] trades cancelled, [{}] bots, [{}] npcs, [{}] ground objects",
				swapped->all_items ? std::string("all") : std::to_string(swapped->changed_items.size()),
				held.instances,
				held.clients,
				held.packets,
				held.cursor_queued,
				held.trades,
				held.bots,
				held.npcs,
				held.objects
			);
		}
	}
	swapped->outgoing.reset();
	hs::content::Registry::Instance().ReleaseRetired();
	SendTaken(notice.set_id, notice.version, true, {});
}

void ClientZonedIn(Client* c)
{
	if (!c || !c->HasHailstoneCap(HAILSTONE_CAP_LIVE_TABLES)) {
		return;
	}
	NoteVersion();
	const uint32 floor = ResetFloor().Floor();
	const uint32 now   = ZoneContentFeed::Version();
	if (!hs::content::AaZoneInNeedsReset(c->HailstoneZoned(), c->HailstoneContentAtLogin(), floor, now)) {
		return;
	}
	auto& owed = Owed()[c->CharacterID()];
	if (owed.entity_id != c->GetID()) {
		owed.queue.Clear();
		owed.entity_id = c->GetID();
	}
	owed.queue.AddTableReset(ZoneAbilities());
	LogInfo(
		"Content registry: [{}] zoned in with content version [{}] (this zone's AA tables were reset at [{}], it is at [{}]): its AA table is reset",
		c->GetCleanName(),
		c->HailstoneContentAtLogin(),
		floor,
		now
	);
}

const std::string& LastError()
{
	return Swap().Error();
}

const ZoneContentFeed::VersionNotice& Pending()
{
	return Swap().Pending();
}

} // namespace ZoneContentRegistry

namespace hs::content::zone {

void OnPrepareSwap(
	uint32 domains, std::function<bool(std::string& error)> prepare, std::function<void()> swap,
	std::function<void()> drop)
{
	ZoneContentRegistry::Swap().AddPair({domains, std::move(prepare), std::move(swap), std::move(drop)});
}

} // namespace hs::content::zone
