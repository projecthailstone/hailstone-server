// The quest manager's timers in the zone state (docs/server/zone-state.md 3.9, 5.2 section 18, 6.2 step 7; slice
// S5-7). The records and the owner pairing are common/zone_state/quest_records.h; this file reads the timer lists and
// puts a saved set back. Everything runs on the zone thread, at a tick boundary.

#include "zone/questmgr.h"

#include "common/eqemu_logsys.h"
#include "common/zone_state/quest_records.h"
#include "zone/client.h"
#include "zone/encounter.h"
#include "zone/entity.h"
#include "zone/mob.h"
#include "zone/npc.h"
#include "zone/zone_state.h"

#include <algorithm>
#include <map>
#include <iterator>

#include "zone/zone_globals.h"

namespace {

namespace zs = hs::zone_state;

// Every mob a quest timer can belong to: the mob list (players, NPCs, pets, bots, mercs) and the encounters, each in
// entity id order (so a load pairs the same way every time).
std::vector<Mob *> TimerOwnersHere()
{
	std::vector<Mob *> out;
	for (const auto &[id, m] : entity_list.GetMobList()) {
		if (m) {
			out.push_back(m);
		}
	}
	std::sort(out.begin(), out.end(), [](Mob *a, Mob *b) { return a->GetID() < b->GetID(); });
	std::vector<Mob *> enc;
	for (const auto &[id, e] : entity_list.GetEncounterList()) {
		if (e) {
			enc.push_back(e);
		}
	}
	std::sort(enc.begin(), enc.end(), [](Mob *a, Mob *b) { return a->GetID() < b->GetID(); });
	out.insert(out.end(), enc.begin(), enc.end());
	return out;
}

void Describe(Mob *m, zs::QuestOwnerRecord &r)
{
	r.entity_id = m->GetID();
	if (m->IsClient()) {
		r.character_id = m->CastToClient()->CharacterID();
	}
	if (m->IsEncounter()) {
		r.encounter = m->CastToEncounter()->GetEncounterName();
	}
}

// Whether the zone state carries this kind of owner, so that a state without its record means "no timers": an
// encounter or an aura (S5-6), or a mob the entity load carries (the same predicate): NPCs (S5-3), pets, swarm pets,
// bots and mercs (S5-5). Players, horses and NPCs on their way out are left alone by the entity load, and keep their
// timers.
bool CarriedKind(Mob *m)
{
	if (m->IsEncounter() || m->IsAura()) {
		return true;
	}
	return zs::ZoneAccess::CarriedMob(m); // NPCs (S5-3); pets, swarm pets, bots and mercs (S5-5)
}

std::string Name(Mob *m)
{
	return fmt::format("{} (entity {}, uid {:#x})", m->GetCleanName(), m->GetID(), m->GetUid());
}

} // namespace

void QuestManager::GatherZoneState(zs::QuestState &out) const
{
	out = zs::QuestState{};
	std::map<uint64, Mob *> owners;
	for (const auto &t : QTimerList) {
		if (!t.mob) {
			continue; // Process drops it at its next check
		}
		owners[t.owner_uid] = t.mob;
		auto &r = out.owners[t.owner_uid];
		Describe(t.mob, r);
		r.timers.push_back({t.name, t.Timer_.SaveState()});
	}
	bool looked_up = false;
	std::map<uint64, Mob *> by_uid;
	for (const auto &p : PTimerList) {
		auto it = owners.find(p.owner_uid);
		Mob *m = it != owners.end() ? it->second : nullptr;
		if (!m) {
			if (!looked_up) {
				for (Mob *x : TimerOwnersHere()) {
					by_uid[x->GetUid()] = x;
				}
				looked_up = true;
			}
			auto b = by_uid.find(p.owner_uid);
			m = b != by_uid.end() ? b->second : nullptr;
		}
		if (!m) {
			continue; // its owner is gone (OwnerGone removes these; nothing can resume it)
		}
		auto &r = out.owners[p.owner_uid];
		Describe(m, r);
		r.paused.push_back({p.name, p.time});
	}
	for (const auto &s : STimerList) {
		out.signals.push_back({s.npc_id, s.signal_id, s.Timer_.SaveState()});
	}
}

void QuestManager::ApplyZoneState(const zs::QuestState &in, std::vector<std::string> &notes)
{
	const std::vector<Mob *> mobs = TimerOwnersHere();

	std::vector<zs::QuestOwnerLive> live;
	live.reserve(mobs.size());
	for (Mob *m : mobs) {
		zs::QuestOwnerLive l;
		l.uid       = m->GetUid();
		l.entity_id = m->GetID();
		if (m->IsClient()) {
			l.character_id = m->CastToClient()->CharacterID();
		}
		if (m->IsEncounter()) {
			l.encounter = m->CastToEncounter()->GetEncounterName();
		}
		l.keep_unnamed = !CarriedKind(m);
		live.push_back(std::move(l));
	}

	// The list surgery (re-key, drop the orphaned, pair, clear) is worked out on plain data (unit-tested), then done.
	std::vector<uint64> running;
	running.reserve(QTimerList.size());
	for (const auto &t : QTimerList) {
		running.push_back(t.mob ? t.mob->GetUid() : 0);
	}
	std::vector<uint64> paused;
	paused.reserve(PTimerList.size());
	for (const auto &p : PTimerList) {
		paused.push_back(p.owner_uid);
	}
	const zs::QuestListsPlan lists = zs::PlanQuestLists(live, running, paused, in.owners);
	const zs::QuestOwnerPlan &plan = lists.owners;
	{
		size_t i = 0;
		for (auto it = QTimerList.begin(); it != QTimerList.end(); ++i) {
			if (lists.running_key[i]) {
				it->owner_uid = lists.running_key[i];
				++it;
			} else {
				it = QTimerList.erase(it);
			}
		}
		i = 0;
		for (auto it = PTimerList.begin(); it != PTimerList.end(); ++i) {
			it = lists.keep_paused[i] ? std::next(it) : PTimerList.erase(it);
		}
	}
	for (size_t i : plan.cleared) {
		notes.push_back(fmt::format("quest timers of {} stopped: the state has none for it", Name(mobs[i])));
	}

	for (const auto &p : plan.pairs) {
		Mob *m = mobs[p.live];
		const auto &r = in.owners.at(p.record_uid);
		for (const auto &t : r.timers) {
			QuestTimer q(0, m, t.name);
			q.Timer_.LoadState(t.timer);
			QTimerList.push_back(std::move(q));
		}
		for (const auto &pt : r.paused) {
			PTimerList.push_back(PausedTimer{m->GetUid(), pt.name, pt.remaining_ms});
		}
		if (p.by != zs::QuestOwnerBy::kUid) {
			notes.push_back(fmt::format("quest timers of saved uid {:#x} went to {} by its {}", p.record_uid, Name(m),
				p.by == zs::QuestOwnerBy::kCharacter ? "character id" : "encounter name"));
		}
	}
	for (uint64 uid : plan.dropped) {
		const auto &r = in.owners.at(uid);
		notes.push_back(fmt::format("{} quest timer(s) and {} paused of saved uid {:#x} (entity {}{}{}) dropped: no "
			"such mob here", r.timers.size(), r.paused.size(), uid, r.entity_id,
			r.character_id ? fmt::format(", character {}", r.character_id) : std::string(),
			r.encounter.empty() ? std::string() : ", encounter " + r.encounter));
	}

	STimerList.clear();
	for (const auto &s : in.signals) {
		SignalTimer t(0, s.npc_id, s.signal_id);
		t.Timer_.LoadState(s.timer);
		STimerList.push_back(std::move(t));
	}
	Changed();
	LogInfo("zonestate: quest timers loaded: [{}] owner(s), [{}] dropped, [{}] cleared, [{}] signal(s)",
		plan.pairs.size(), plan.dropped.size(), plan.cleared.size(), in.signals.size());
}
