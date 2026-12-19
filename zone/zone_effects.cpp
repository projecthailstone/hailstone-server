// The zone's side of hs_zone_effects (docs/server/zone-state.md 10.1 and 10.3, slice S5-12): the writers, the grant
// context and reward credits, and the restore a load from a copy runs (ZoneAccess::ApplyEffects). See
// zone/zone_effects.h and common/hs_zone_effects.h.

#include "zone/zone_effects.h"

#include "common/dbcore.h"
#include "common/eq_packet_structs.h"
#include "common/hs_world_container.h"
#include "common/hs_zone_effects.h"
#include "common/rulesys.h"
#include "common/strings.h"
#include "zone/client.h"
#include "zone/corpse.h"
#include "zone/entity.h"
#include "zone/event_codes.h"
#include "zone/npc.h"
#include "zone/object.h"
#include "zone/spawn2.h"
#include "zone/zone.h"
#include "zone/zone_state.h"
#include "zone/zonedb.h"

#include <algorithm>
#include <chrono>
#include <set>
#include <uv.h>

#include "zone/zone_globals.h"

namespace ze = hs::zone_effects;

namespace hs::effects {

namespace {

// class Z (per zone thread): the grant context and the credits a load armed.
thread_local ze::GrantContext t_grants;
thread_local int              t_exp_depth      = 0;
thread_local uint32           t_container_user = 0;
thread_local bool             t_credits_armed  = false;

uint64 NowMs()
{
	return static_cast<uint64>(std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::steady_clock::now().time_since_epoch()).count());
}

ze::Effect Base(ze::Kind kind)
{
	ze::Effect e;
	e.kind = kind;
	if (zone) {
		e.zone_id     = zone->GetZoneID();
		e.instance_id = zone->GetInstanceID();
		e.zone_seq    = zone->GetEffectsSeq();
	}
	return e;
}

void Write(const ze::Effect &e)
{
	if (!zone) {
		return;
	}
	if (!ze::DbWrite(database, e)) {
		LogError("zone effects: the {} row (uid [{}], slot [{}], item [{}]) was not written", ze::KindName(e.kind),
			e.entity_uid, e.slot, e.item_id);
	}
}

// Skipped (credit taken) or written; true: hand it out.
bool Grant(Client *c, ze::Grant g, const std::string &what)
{
	if (!c) {
		return true;
	}
	g.character_id = c->CharacterID();
	switch (t_grants.Decide(g, NowMs())) {
		case ze::GrantContext::Decision::NotAGrant:
			return true;
		case ze::GrantContext::Decision::Skip:
			LogInfo("zone effects: {} to [{}] skipped: a reward credit of the load matched it (source uid [{}], event "
				"key [{}]; the player already has it)", what, c->GetCleanName(), g.source_uid, g.event_key);
			return false;
		case ze::GrantContext::Decision::Write:
			break;
	}
	Write([&] {
		ze::Effect e = ze::GrantEffect(g);
		const ze::Effect b = Base(ze::Kind::Grant);
		e.zone_id     = b.zone_id;
		e.instance_id = b.instance_id;
		e.zone_seq    = b.zone_seq;
		return e;
	}());
	return true;
}

Corpse *CorpseByUid(uint64 uid)
{
	if (!uid) {
		return nullptr;
	}
	for (const auto &[id, c] : entity_list.GetCorpseList()) {
		if (c && c->GetUid() == uid) {
			return c;
		}
	}
	return nullptr;
}

Object *ObjectByUid(uint64 uid)
{
	for (const auto &[id, o] : entity_list.GetObjectList()) {
		if (o && o->GetUid() == uid) {
			return o;
		}
	}
	return nullptr;
}

Object *ObjectByDbId(uint32 db_id)
{
	if (!db_id) {
		return nullptr;
	}
	for (const auto &[id, o] : entity_list.GetObjectList()) {
		if (o && o->GetDBID() == db_id) {
			return o;
		}
	}
	return nullptr;
}

} // namespace

PacketScope::PacketScope() { t_grants.EnterPacket(); }
PacketScope::~PacketScope() { t_grants.LeavePacket(); }

SourceScope::SourceScope(uint64 source_uid, uint32 event_id, std::string_view data)
{
	const bool named = event_id == EVENT_TIMER || event_id == EVENT_SIGNAL;
	const auto prev  = t_grants.EnterSource(source_uid, event_id, named ? data : std::string_view{});
	prev_on_  = prev.on;
	prev_uid_ = prev.uid;
	prev_key_ = prev.key;
}

SourceScope::~SourceScope()
{
	t_grants.LeaveSource(ze::GrantContext::Source{prev_on_, prev_uid_, prev_key_});
}

ExpGrantScope::ExpGrantScope() { ++t_exp_depth; }
ExpGrantScope::~ExpGrantScope() { --t_exp_depth; }
bool ExpGrantScope::Active() { return t_exp_depth > 0; }

ContainerUser::ContainerUser(uint32 character_id) : prev_(t_container_user) { t_container_user = character_id; }
ContainerUser::~ContainerUser() { t_container_user = prev_; }

uint32 ContainerUserNow(uint32 parent_id)
{
	if (t_container_user) {
		return t_container_user;
	}
	const Object *o = ObjectByDbId(parent_id);
	return o ? hs::world_container::Effective(o->GetUserId(), o->GetLastUserId()) : 0;
}

OneTransaction::OneTransaction(DBcore &db, std::string_view what, bool enabled) : what_(what)
{
	if (!enabled || db.UnitActiveHere()) {
		return;
	}
	if (db.TransactionBeginStrict().Success()) {
		db_ = &db;
	}
}

OneTransaction::~OneTransaction()
{
	if (!db_) {
		return;
	}
	if (db_->TransactionStrictFailed()) {
		db_->TransactionRollbackStrict();
		LogError("zone effects: the {} was rolled back (a statement in it failed)", what_);
		return;
	}
	if (!db_->TransactionCommitStrict().Success()) {
		LogError("zone effects: the {} did not commit", what_);
	}
}

bool GrantItem(Client *c, uint32 item_id, int32 charges)
{
	ze::Grant g;
	g.item_id = item_id;
	g.charges = charges;
	return Grant(c, g, fmt::format("item {} x{}", item_id, charges));
}

bool GrantCoin(Client *c, int64 copper)
{
	if (copper <= 0) {
		return true;
	}
	ze::Grant g;
	g.coin = copper;
	return Grant(c, g, fmt::format("{} copper", copper));
}

bool GrantExp(Client *c, int64 exp, int64 aa_exp)
{
	if (exp <= 0 && aa_exp <= 0) {
		return true;
	}
	ze::Grant g;
	g.exp    = std::max<int64>(0, exp);
	g.aa_exp = std::max<int64>(0, aa_exp);
	return Grant(c, g, fmt::format("{} exp and {} AA exp", g.exp, g.aa_exp));
}

void CorpseItemTaken(Corpse *corpse, Client *looter, uint32 item_id, int16 equip_slot, int32 charges)
{
	if (!corpse || !corpse->IsNPCCorpse()) {
		return; // a player corpse's items are the player DB's (character_corpse_items), deleted in the same unit
	}
	ze::Effect e   = Base(ze::Kind::CorpseItemTaken);
	e.entity_uid   = corpse->GetUid();
	e.slot         = static_cast<uint16>(equip_slot);
	e.character_id = looter ? looter->CharacterID() : 0;
	e.item_id      = item_id;
	e.charges      = charges;
	Write(e);
}

void CorpseCoinTaken(Corpse *corpse, Client *looter, int64 copper)
{
	if (!corpse || !corpse->IsNPCCorpse() || copper <= 0) {
		return;
	}
	ze::Effect e   = Base(ze::Kind::CorpseItemTaken);
	e.entity_uid   = corpse->GetUid();
	e.character_id = looter ? looter->CharacterID() : 0;
	e.coin         = copper;
	Write(e);
}

void ObjectTaken(Object *object, uint32 character_id)
{
	if (!object) {
		return;
	}
	ze::Effect e   = Base(ze::Kind::ObjectTaken);
	e.entity_uid   = object->GetUid();
	e.slot         = object->GetGroundItemId();
	e.character_id = character_id;
	e.item_id      = object->GetItemID();
	Write(e);
}

void ObjectDropped(Object *object, uint32 character_id)
{
	if (!object || !object->GetGroundItemId()) {
		return; // only a persisted drop (ZoneState:PersistGroundItems) can be made again from its row
	}
	ze::Effect e   = Base(ze::Kind::ObjectDropped);
	e.entity_uid   = object->GetUid();
	e.slot         = object->GetGroundItemId();
	e.character_id = character_id;
	e.item_id      = object->GetItemID();
	Write(e);
}

void NpcDied(NPC *npc, Corpse *corpse)
{
	if (!npc || npc->IsBot() || npc->IsMerc() || npc->GetSwarmInfo() || (npc->GetOwnerID() && !npc->IsCharmed())) {
		return;
	}
	ze::Effect e = Base(ze::Kind::NpcDied);
	e.entity_uid = npc->GetUid();
	e.slot       = npc->respawn2 ? npc->respawn2->GetID() : 0;
	ze::DeathData d;
	d.npc_type_id = npc->GetNPCTypeID();
	if (corpse) {
		hs::zone_state::ZoneAccess::CorpseDeathData(corpse, UnixNowMs(), d);
		e.coin       = static_cast<int64>(corpse->GetCopper()) + static_cast<int64>(corpse->GetSilver()) * 10 +
			static_cast<int64>(corpse->GetGold()) * 100 + static_cast<int64>(corpse->GetPlatinum()) * 1000;
	}
	e.data = ze::EncodeDeath(d);
	Write(e);
}

void MerchantStock(uint32 merchant_id, uint32 item_id, int32 charges)
{
	ze::Effect e = Base(ze::Kind::MerchantStock);
	e.slot       = merchant_id;
	e.item_id    = item_id;
	e.charges    = charges;
	Write(e);
}

void ContainerChanged(uint32 parent_id, uint32 zone_id, uint32 character_id)
{
	if (!parent_id || !zone || zone_id != zone->GetZoneID()) {
		return;
	}
	ze::Effect e   = Base(ze::Kind::ContainerChanged);
	// A move saves a container two or three times (Object::PutItem, then Object::Save), each a row; a load reads the
	// container once whatever the number of rows (PlanRestore keeps the last).
	Object    *o   = ObjectByDbId(parent_id);
	e.entity_uid   = o ? o->GetUid() : 0;
	e.slot         = parent_id;
	e.character_id = character_id ? character_id : t_container_user;
	Write(e);
}

bool Restore(uint64 snapshot_seq, bool arm_credits, std::vector<std::string> &notes)
{
	if (!zone) {
		notes.push_back("effects: no zone");
		return false;
	}
	std::vector<ze::Effect> rows;
	std::string             error;
	if (!ze::DbLoad(database, zone->GetZoneID(), zone->GetInstanceID(), snapshot_seq, rows, error)) {
		notes.push_back("effects: not read: " + error);
		return false;
	}
	if (!error.empty()) {
		notes.push_back("effects: " + error);
	}
	ze::RestorePlan plan = ze::PlanRestore(std::move(rows), snapshot_seq);
	for (const auto &n : plan.notes) {
		notes.push_back("effects: " + n);
	}
	hs::zone_state::ZoneAccess::ApplyEffects(plan, notes);
	if (arm_credits && !plan.credits.empty()) {
		const uint64 lifetime = static_cast<uint64>(std::max(0, RuleI(ZoneState, ReplayCreditSeconds))) * 1000;
		const size_t n        = t_grants.credits().Arm(plan.credits, NowMs(), lifetime);
		t_credits_armed       = true;
		notes.push_back(fmt::format("effects: {} reward credit(s) armed for {} ms", n, lifetime));
	}
	zone->RaiseStateSeq(plan.max_seq);
	notes.push_back(fmt::format("effects: {} step(s) applied from the rows above seq {} (highest seq {})",
		plan.steps.size(), snapshot_seq, plan.max_seq));
	return true;
}

void Process()
{
	if (!t_credits_armed) {
		return;
	}
	if (const size_t n = t_grants.credits().Expire(NowMs()); n > 0) {
		LogInfo("zone effects: [{}] reward credit(s) dropped unused (the replay took another path; the players keep "
			"what the first run gave)", n);
	}
	t_credits_armed = !t_grants.credits().empty();
}

uint64 UnixNowMs()
{
	return static_cast<uint64>(std::chrono::duration_cast<std::chrono::milliseconds>(
		std::chrono::system_clock::now().time_since_epoch()).count());
}

size_t CreditsLeft()
{
	return t_grants.credits().size();
}

void Describe(uint64 above_seq, uint32 limit, std::vector<std::string> &lines)
{
	if (!zone) {
		return;
	}
	std::vector<ze::Effect> rows;
	std::string             error;
	if (!ze::DbLoad(database, zone->GetZoneID(), zone->GetInstanceID(), above_seq, rows, error)) {
		lines.push_back("effects not read: " + error);
		return;
	}
	lines.push_back(fmt::format("effects: {} row(s) above seq {}; seq now {} (effects at {}); credits {}; pid {}",
		rows.size(), above_seq, zone->GetStateSeq(), zone->GetEffectsSeq(), t_grants.credits().size(), uv_os_getpid()));
	const size_t first = rows.size() > limit ? rows.size() - limit : 0;
	for (size_t i = first; i < rows.size(); ++i) {
		const auto &r = rows[i];
		std::string extra;
		if (r.kind == ze::Kind::NpcDied && !r.data.empty()) {
			ze::DeathData d;
			std::string   why;
			extra = ze::DecodeDeath(r.data, d, why) ?
				fmt::format(" corpse_uid {} npc_type {} loot {}", d.corpse_uid, d.npc_type_id, d.loot.size()) :
				" data " + why;
		}
		lines.push_back(fmt::format("effect {} seq {} {} uid {} slot {} char {} item {} charges {} coin {} exp {} aa {}{}",
			r.id, r.zone_seq, ze::KindName(r.kind), r.entity_uid, r.slot, r.character_id, r.item_id, r.charges, r.coin,
			r.exp, r.aa_exp, extra));
	}
}

} // namespace hs::effects

// ---------------------------------------------------------------------------------------------------------------------
// The restore (ZoneAccess: the friend of Zone, EntityList, NPC, Corpse, Object and Spawn2).

namespace hs::zone_state {

std::vector<NpcLootItemRecord> ZoneAccess::CorpseLoot(Corpse *c)
{
	std::vector<NpcLootItemRecord> out;
	if (!c) {
		return out;
	}
	for (const LootItem *i : c->m_item_list) {
		if (i) {
			out.push_back(LootItemRecordOf(*i));
		}
	}
	return out;
}

void ZoneAccess::CorpseDeathData(Corpse *c, uint64 now_ms, ze::DeathData &d)
{
	if (!c) {
		return;
	}
	const auto left = [](const Timer &t) -> uint32 {
		return t.Enabled() ? std::max<uint32>(1, std::min<uint32>(t.GetRemainingTime(), ze::kTimerOff - 1)) :
			ze::kTimerOff;
	};
	d.corpse_uid   = c->GetUid();
	d.loot         = CorpseLoot(c);
	d.looters      = LootersOf(c->m_allowed_looters);
	d.placed       = true;
	d.name         = std::string(c->corpse_name, strnlen(c->corpse_name, sizeof(c->corpse_name)));
	d.x            = c->m_Position.x;
	d.y            = c->m_Position.y;
	d.z            = c->m_Position.z;
	d.heading      = c->m_Position.w;
	d.race         = c->race;
	d.gender       = c->gender;
	d.class_id     = c->class_;
	d.deity        = c->deity;
	d.level        = c->level;
	d.texture      = c->texture;
	d.helm_texture = c->helmtexture;
	d.size         = c->size;
	d.use_model    = c->use_model;
	d.died_at_ms   = now_ms;
	d.decay_ms     = left(c->m_corpse_decay_timer);
	d.unlock_ms    = left(c->m_corpse_delay_timer);
}

void ZoneAccess::ApplyEffects(const hs::zone_effects::RestorePlan &plan, std::vector<std::string> &notes)
{
	bool ground_items = false;
	for (const auto &s : plan.steps) {
		const auto &r = s.row;
		switch (s.kind) {
			case ze::Kind::NpcDied: {
				NPC *n = nullptr;
				for (const auto &[id, npc] : entity_list.npc_list) {
					if (npc && npc->GetUid() == r.entity_uid) {
						n = npc;
						break;
					}
				}
				const ze::DeathData &d    = s.death;
				Corpse              *have = hs::effects::CorpseByUid(d.corpse_uid);
				Spawn2              *sp   = n ? n->respawn2 : nullptr;
				std::string          made;
				if (d.corpse_uid && !have) {
					const ze::CorpseTimes t = ze::CorpseTimesAt(d, hs::effects::UnixNowMs());
					Corpse               *c = nullptr;
					if (t.decayed) {
						made = fmt::format("; its corpse uid {} would have decayed by now: not made", d.corpse_uid);
					} else if (d.placed) {
						// where and as it died (the NPC may have moved on, or not be in the copy at all: spawned after it)
						c = new Corpse(d.npc_type_id, glm::vec4(d.x, d.y, d.z, d.heading), static_cast<uint8>(d.gender),
							static_cast<uint16>(d.race), static_cast<uint8>(d.class_id), static_cast<uint8>(d.deity),
							static_cast<uint8>(d.level), d.size, static_cast<uint8>(d.texture),
							static_cast<uint8>(d.helm_texture), static_cast<uint16>(d.use_model));
						strn0cpy(c->corpse_name, d.name.c_str(), sizeof(c->corpse_name));
						strn0cpy(c->name, c->corpse_name, sizeof(c->name));
						c->m_npc_uid = r.entity_uid;
						for (const auto &l : d.loot) {
							c->m_item_list.push_back(NewLootItem(l));
						}
					} else if (n) {
						// a row without the place: from the copy's NPC
						LootItems loot;
						for (const auto &l : d.loot) {
							loot.push_back(NewLootItem(l));
						}
						const uint32 decay = n->GetLevel() > 54 ? RuleI(NPC, MajorNPCCorpseDecayTime) :
							RuleI(NPC, MinorNPCCorpseDecayTime);
						c = new Corpse(n, &loot, n->GetNPCTypeID(), &n->NPCTypedata, decay);
						for (auto *left : loot) {
							delete left; // the constructor took the list; anything left is ours
						}
					} else {
						made = fmt::format("; its corpse uid {} has no recorded place and the NPC is not in the copy: "
							"not made", d.corpse_uid);
					}
					if (c) {
						c->m_uid = d.corpse_uid;
						const int64 coin = std::max<int64>(0, s.corpse_coin);
						c->SetCash(static_cast<uint32>(coin % 10), static_cast<uint32>((coin / 10) % 10),
							static_cast<uint32>((coin / 100) % 10), static_cast<uint32>(coin / 1000));
						if (t.known) {
							if (t.decay_left_ms == ze::kTimerOff) {
								c->m_corpse_decay_timer.Disable();
							} else {
								c->m_corpse_decay_timer.Start(t.decay_left_ms);
							}
							if (t.unlock_left_ms == ze::kTimerOff) {
								c->m_corpse_delay_timer.Disable();
							} else {
								c->m_corpse_delay_timer.Start(t.unlock_left_ms);
							}
						} else if (d.placed) {
							c->m_corpse_decay_timer.Start(d.level > 54 ? RuleI(NPC, MajorNPCCorpseDecayTime) :
								RuleI(NPC, MinorNPCCorpseDecayTime));
							c->m_corpse_delay_timer.Start(RuleI(NPC, CorpseUnlockTimer));
						}
						// who may loot (the killer, their group or raid), unless the unlock timer would have fired
						SetLooters(c->m_allowed_looters, t.keep_looters ? d.looters : LooterSlots{});
						c->UpdateEquipmentLight();
						c->UpdateActiveLight();
						made = fmt::format(", corpse uid {} made with {} item(s), {} copper and {} looter(s){}",
							d.corpse_uid, d.loot.size(), coin, t.keep_looters ? d.looters.size() : 0,
							d.placed ? " where it died" : " where the copy had the NPC");
					}
					if (n) {
						RemoveNpcQuietly(n);
					}
					if (c) {
						entity_list.AddCorpse(c);
						if (entity_list.GetClientList().size() > 0) { // a load in place (#zonestate load ... effects)
							EQApplicationPacket app;
							c->CreateSpawnPacket(&app, c);
							entity_list.QueueClients(nullptr, &app);
						}
					}
				} else if (n) {
					RemoveNpcQuietly(n);
					made = have ? " (its corpse is in the copy)" : " (no corpse)";
				}
				notes.push_back(fmt::format("effects: NPC uid {} died after the copy: {}{}", r.entity_uid,
					n ? "removed" : "not in the copy", made));
				if (!sp && r.slot) {
					LinkedListIterator<Spawn2 *> it(zone->spawn2_list);
					it.Reset();
					while (it.MoreElements()) {
						if (it.GetData()->GetID() == r.slot) {
							sp = it.GetData();
							break;
						}
						it.Advance();
					}
				}
				if (sp && !sp->NPCPointerValid()) {
					const uint32 left = database.GetSpawnTimeLeft(sp->GetID(), zone->GetInstanceID());
					sp->SetTimer(left ? left * 1000 : 1);
					notes.push_back(fmt::format("effects: spawn2 {} waits {} s (respawn_times)", sp->GetID(), left));
				}
				break;
			}
			case ze::Kind::CorpseItemTaken: {
				Corpse *c = hs::effects::CorpseByUid(r.entity_uid);
				if (!c) {
					notes.push_back(fmt::format("effects: corpse uid {} of a loot after the copy is not here",
						r.entity_uid));
					break;
				}
				if (r.item_id == 0) {
					c->RemoveCash();
					break;
				}
				LootItem *hit = nullptr;
				for (LootItem *i : c->m_item_list) {
					if (i && i->item_id == r.item_id && static_cast<uint16>(i->equip_slot) == static_cast<uint16>(r.slot)) {
						hit = i;
						break;
					}
				}
				if (!hit) {
					for (LootItem *i : c->m_item_list) {
						if (i && i->item_id == r.item_id) {
							hit = i;
							break;
						}
					}
				}
				if (hit) {
					c->RemoveItem(hit);
				} else {
					notes.push_back(fmt::format("effects: item {} looted after the copy is not on corpse uid {}",
						r.item_id, r.entity_uid));
				}
				break;
			}
			case ze::Kind::ObjectTaken: {
				Object *o = hs::effects::ObjectByUid(r.entity_uid);
				if (!o) {
					break; // not in the copy (dropped and taken after it)
				}
				if (o->m_ground_spawn) {
					o->respawn_timer.Start();
					auto app = new EQApplicationPacket(OP_ClickObject, sizeof(ClickObject_Struct));
					auto co  = reinterpret_cast<ClickObject_Struct *>(app->pBuffer);
					co->drop_id = o->GetID();
					entity_list.QueueClients(nullptr, app, false);
					safe_delete(app);
				} else {
					o->m_ground_id = 0; // its row went with the pickup
					auto app = new EQApplicationPacket(OP_ClickObject, sizeof(ClickObject_Struct));
					auto co  = reinterpret_cast<ClickObject_Struct *>(app->pBuffer);
					co->drop_id = o->GetID();
					entity_list.QueueClients(nullptr, app, false);
					safe_delete(app);
					entity_list.RemoveObject(o->GetID());
				}
				break;
			}
			case ze::Kind::ObjectDropped:
				ground_items = true;
				break;
			case ze::Kind::MerchantStock:
				ReloadTempMerchant(r.slot);
				break;
			case ze::Kind::ContainerChanged: {
				Object *o = hs::effects::ObjectByDbId(r.slot);
				if (!o || !o->m_inst || !o->m_inst->IsType(EQ::item::ItemClassBag)) {
					notes.push_back(fmt::format("effects: world container {} is not here", r.slot));
					break;
				}
				for (uint8 i = EQ::invbag::SLOT_BEGIN; i <= EQ::invbag::SLOT_END; ++i) {
					o->m_inst->DeleteItem(i);
				}
				// the rows' last user too (slice WC): newer than the copy's
				o->m_last_user_id = database.LoadWorldContainer(r.slot, o->m_inst);
				break;
			}
			case ze::Kind::Grant:
				break; // credits, armed by the caller
		}
	}
	if (ground_items) {
		const int n = zone->LoadGroundItems();
		notes.push_back(fmt::format("effects: {} ground item(s) dropped after the copy put back from hs_ground_items",
			n));
	}
}

void ZoneAccess::ReloadTempMerchant(uint32 merchant_id)
{
	auto results = database.QueryDatabase(fmt::format(
		"SELECT `slot`, `charges`, `itemid` FROM `merchantlist_temp` WHERE `npcid` = {} AND `zone_id` = {} AND "
		"`instance_id` = {} ORDER BY `slot`",
		merchant_id, zone->GetZoneID(), zone->GetInstanceID()));
	if (!results.Success()) {
		return;
	}
	std::list<TempMerchantList> list;
	for (auto row = results.begin(); row != results.end(); ++row) {
		TempMerchantList t;
		t.npcid    = merchant_id;
		t.slot     = Strings::ToUnsignedInt(row[0]);
		t.charges  = Strings::ToUnsignedInt(row[1]);
		t.item     = Strings::ToUnsignedInt(row[2]);
		t.origslot = t.slot;
		list.push_back(t);
	}
	zone->tmpmerchanttable[merchant_id] = list;
}

} // namespace hs::zone_state
