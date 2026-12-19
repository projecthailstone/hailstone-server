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
#include "common/zone_state/zone_records.h"

#include "common/strings.h"
#include "common/zone_state/system_records.h"

#include <algorithm>
#include <cstring>
#include <set>

namespace hs::zone_state {

TimerState DisabledTimer(uint32 period_ms)
{
	TimerState t;
	t.enabled           = false;
	t.remaining_ms      = 0;
	t.period_ms         = period_ms;
	t.set_at_trigger_ms = period_ms;
	t.accurate          = false;
	return t;
}

namespace timer_default {
TimerState ZoneAutoshutdown() { return DisabledTimer(0); }
TimerState ZoneClientAuth() { return Timer::DefaultState(60 * 1000); }
TimerState ZoneInitGrids() { return Timer::DefaultState(10000); }
TimerState ZoneQGlobalPurge() { return Timer::DefaultState(30000); }
TimerState ZoneSpawn2() { return Timer::DefaultState(1000); }
TimerState ZoneHotReload() { return Timer::DefaultState(1000); }
TimerState ZoneFellowship() { return Timer::DefaultState(30000); }
TimerState ZoneFellowshipBuff() { return DisabledTimer(0); }
TimerState ZoneMobSettle() { return DisabledTimer(0); }
TimerState SpawnConditionMinute() { return Timer::DefaultState(3000); }
TimerState EntityObject() { return Timer::DefaultState(5000); }
TimerState EntityDoor() { return Timer::DefaultState(5000); }
TimerState EntityCorpse() { return Timer::DefaultState(2000); }
TimerState EntityGroup() { return Timer::DefaultState(1000); }
TimerState EntityRaid() { return Timer::DefaultState(1000); }
TimerState EntityTrap() { return Timer::DefaultState(1000); }
TimerState Spawn() { return Timer::DefaultState(100000); }
TimerState DoorClose() { return DisabledTimer(5000); }
TimerState GroundSpawnRespawn() { return DisabledTimer(0); }
TimerState GroundSpawnDecay() { return DisabledTimer(300000); }
TimerState DroppedItemDecay() { return DisabledTimer(300000); }
TimerState TrapRespawn() { return DisabledTimer(600000); }
TimerState TrapCheckArea() { return Timer::DefaultState(1000); }
TimerState TrapReset() { return DisabledTimer(5000); }
} // namespace timer_default

// ---------------------------------------------------------------------------------------------------------------------
// Timers

namespace {
thread_local bool t_timers_without_left = false;
}

TimersWithoutTimeLeft::TimersWithoutTimeLeft() : was_(t_timers_without_left)
{
	t_timers_without_left = true;
}

TimersWithoutTimeLeft::~TimersWithoutTimeLeft()
{
	t_timers_without_left = was_;
}

Fields EncodeTimer(const TimerState &t, const TimerState &def)
{
	Fields f;
	f.BoolIf(kTagTimerEnabled, t.enabled, def.enabled);
	if (t.enabled && !t_timers_without_left) {
		f.SintIf(kTagTimerRemainingMs, t.remaining_ms, def.remaining_ms);
	}
	f.VarintIf(kTagTimerPeriodMs, t.period_ms, def.period_ms);
	f.VarintIf(kTagTimerSetAtTriggerMs, t.set_at_trigger_ms, def.set_at_trigger_ms);
	f.BoolIf(kTagTimerAccurate, t.accurate, def.accurate);
	return f;
}

namespace {

void PutTimer(Fields &f, uint32 tag, const TimerState &t, const TimerState &def)
{
	if (t == def) {
		return;
	}
	NestedList list;
	list.Add(kKindTimer, EncodeTimer(t, def));
	f.Nested(tag, list);
}

// A timer the owner holds by pointer: written whenever it exists, even in its default state.
void PutOptionalTimer(Fields &f, uint32 tag, const std::optional<TimerState> &t)
{
	if (!t) {
		return;
	}
	NestedList list;
	list.Add(kKindTimer, EncodeTimer(*t, TimerState{}));
	f.Nested(tag, list);
}

bool ReadTimerRecord(std::string_view fields, const TimerState &def, TimerState &out, std::string &error)
{
	FieldView v;
	if (!v.Parse(fields, error, 1)) {
		return false;
	}
	out.enabled           = v.B(kTagTimerEnabled, def.enabled);
	out.remaining_ms      = out.enabled ? v.S(kTagTimerRemainingMs, def.remaining_ms) : 0;
	out.period_ms         = static_cast<uint32>(v.U(kTagTimerPeriodMs, def.period_ms));
	out.set_at_trigger_ms = static_cast<uint32>(v.U(kTagTimerSetAtTriggerMs, def.set_at_trigger_ms));
	out.accurate          = v.B(kTagTimerAccurate, def.accurate);
	if (v.wire_error()) {
		error = "a timer field has the wrong wire type";
		return false;
	}
	return true;
}

bool GetNestedOne(const FieldView &view, uint32 tag, uint32 kind, std::string_view &fields, std::string &error)
{
	std::vector<FieldView::NestedRecord> list;
	if (!view.Nested(tag, list)) {
		error = "tag " + std::to_string(tag) + " is not a nested list";
		return false;
	}
	if (list.size() != 1 || list[0].kind != kind) {
		error = "tag " + std::to_string(tag) + " does not hold one record of kind " + std::to_string(kind);
		return false;
	}
	fields = list[0].fields;
	return true;
}

bool DecodeOptionalTimer(const FieldView &view, uint32 tag, std::optional<TimerState> &out, std::string &error)
{
	out.reset();
	if (!view.Has(tag)) {
		return true;
	}
	std::string_view fields;
	if (!GetNestedOne(view, tag, kKindTimer, fields, error)) {
		return false;
	}
	TimerState t;
	if (!ReadTimerRecord(fields, TimerState{}, t, error)) {
		return false;
	}
	out = t;
	return true;
}

bool ParseNested(
	const FieldView &view, uint32 tag, uint32 kind, std::vector<FieldView> &out, std::string &error)
{
	out.clear();
	std::vector<FieldView::NestedRecord> list;
	if (!view.Nested(tag, list)) {
		error = "tag " + std::to_string(tag) + " is not a nested list";
		return false;
	}
	for (const auto &r : list) {
		if (r.kind != kind) {
			error = "tag " + std::to_string(tag) + " holds a record of kind " + std::to_string(r.kind) +
				", not " + std::to_string(kind);
			return false;
		}
		FieldView v;
		if (!v.Parse(r.fields, error, 1)) {
			return false;
		}
		out.push_back(std::move(v));
	}
	return true;
}

bool WireOk(const FieldView &v, const char *what, std::string &error)
{
	if (v.wire_error()) {
		error = std::string("a ") + what + " field has the wrong wire type";
		return false;
	}
	return true;
}

} // namespace

bool DecodeTimer(const FieldView &view, uint32 tag, const TimerState &def, TimerState &out, std::string &error)
{
	if (!view.Has(tag)) {
		out = def;
		if (!out.enabled) {
			out.remaining_ms = 0;
		}
		return true;
	}
	std::string_view fields;
	if (!GetNestedOne(view, tag, kKindTimer, fields, error)) {
		return false;
	}
	return ReadTimerRecord(fields, def, out, error);
}

// ---------------------------------------------------------------------------------------------------------------------
// Encoders

Fields EncodeZone(const ZoneRecord &r)
{
	Fields f;
	if (!r.variables.empty()) {
		NestedList l;
		for (const auto &[name, value] : r.variables) {
			Fields e;
			e.Bytes(kTagZoneVariableName, name).Bytes(kTagZoneVariableValue, value);
			l.Add(kKindZoneVariable, e);
		}
		f.Nested(kTagZoneVariables, l);
	}
	if (!r.timers.empty()) {
		NestedList l;
		for (const auto &t : r.timers) {
			Fields e;
			e.Bytes(kTagZoneTimerName, t.name);
			NestedList tl;
			tl.Add(kKindTimer, EncodeTimer(t.timer, TimerState{}));
			e.Nested(kTagZoneTimerTimer, tl);
			l.Add(kKindZoneTimer, e);
		}
		f.Nested(kTagZoneTimers, l);
	}
	if (!r.paused_timers.empty()) {
		NestedList l;
		for (const auto &t : r.paused_timers) {
			Fields e;
			e.Bytes(kTagZonePausedTimerName, t.name).VarintIf(kTagZonePausedTimerRemainingMs, t.remaining_ms, 0);
			l.Add(kKindZonePausedTimer, e);
		}
		f.Nested(kTagZonePausedTimers, l);
	}
	if (!r.signals.empty()) {
		NestedList l;
		for (int32 s : r.signals) {
			Fields e;
			e.SintIf(kTagZoneSignalSignal, s, 0);
			l.Add(kKindZoneSignal, e);
		}
		f.Nested(kTagZoneSignals, l);
	}
	f.VarintIf(kTagZoneEqHour, r.eq_hour, 0)
		.VarintIf(kTagZoneEqMinute, r.eq_minute, 0)
		.VarintIf(kTagZoneEqDay, r.eq_day, 0)
		.VarintIf(kTagZoneEqMonth, r.eq_month, 0)
		.VarintIf(kTagZoneEqYear, r.eq_year, 0)
		.SintIf(kTagZoneEqStartReal, r.eq_start_real, 0)
		.SintIf(kTagZoneEqTimezone, r.eq_timezone, 0)
		.VarintIf(kTagZoneWeather, r.weather, 0)
		.VarintIf(kTagZoneWeatherIntensity, r.weather_intensity, 0)
		.SintIf(kTagZoneWeatherNext, r.weather_next, 0);
	PutOptionalTimer(f, kTagZoneWeatherTimer, r.weather_timer);
	PutOptionalTimer(f, kTagZoneInstanceTimer, r.instance_timer);
	PutOptionalTimer(f, kTagZoneInstanceShutdownTimer, r.instance_shutdown_timer);
	PutOptionalTimer(f, kTagZoneInstanceWarningTimer, r.instance_warning_timer);
	PutTimer(f, kTagZoneAutoshutdownTimer, r.autoshutdown_timer, timer_default::ZoneAutoshutdown());
	PutTimer(f, kTagZoneClientauthTimer, r.clientauth_timer, timer_default::ZoneClientAuth());
	PutTimer(f, kTagZoneInitgridsTimer, r.initgrids_timer, timer_default::ZoneInitGrids());
	PutTimer(f, kTagZoneQglobalPurgeTimer, r.qglobal_purge_timer, timer_default::ZoneQGlobalPurge());
	PutTimer(f, kTagZoneSpawn2Timer, r.spawn2_timer, timer_default::ZoneSpawn2());
	PutTimer(f, kTagZoneHotReloadTimer, r.hot_reload_timer, timer_default::ZoneHotReload());
	PutTimer(f, kTagZoneFellowshipTimer, r.fellowship_timer, timer_default::ZoneFellowship());
	PutTimer(f, kTagZoneFellowshipBuffTimer, r.fellowship_buff_timer, timer_default::ZoneFellowshipBuff());
	PutTimer(f, kTagZoneMobSettleTimer, r.mob_settle_timer, timer_default::ZoneMobSettle());
	f.VarintIf(kTagZoneSettleOldClientCount, r.settle_old_client_count, 0);
	if (!r.client_auth.empty()) {
		NestedList l;
		for (const auto &a : r.client_auth) {
			Fields e;
			e.VarintIf(kTagZoneClientAuthIp, a.ip, 0)
				.VarintIf(kTagZoneClientAuthWid, a.wid, 0)
				.VarintIf(kTagZoneClientAuthAccountId, a.account_id, 0)
				.SintIf(kTagZoneClientAuthAdmin, a.admin, 0)
				.VarintIf(kTagZoneClientAuthCharacterId, a.character_id, 0)
				.VarintIf(kTagZoneClientAuthLsId, a.ls_id, 0)
				.BoolIf(kTagZoneClientAuthTellsOff, a.tells_off, false)
				.BytesIf(kTagZoneClientAuthCharacterName, a.character_name, "")
				.BytesIf(kTagZoneClientAuthLsKey, a.ls_key, "")
				.BoolIf(kTagZoneClientAuthStale, a.stale, false)
				.VarintIf(kTagZoneClientAuthHailstoneProtocol, a.hailstone_protocol, 0)
				.VarintIf(kTagZoneClientAuthHailstoneCaps, a.hailstone_caps, 0)
				.VarintIf(kTagZoneClientAuthHailstoneContent, a.hailstone_content, 0)
				.BoolIf(kTagZoneClientAuthHailstoneZoning, a.hailstone_zoning, false);
			if (a.hailstone_session != 0) {
				e.Fixed64(kTagZoneClientAuthHailstoneSession, a.hailstone_session);
			}
			e.BoolIf(kTagZoneClientAuthHailstoneLocal, a.hailstone_local, false);
			l.Add(kKindZoneClientAuth, e);
		}
		f.Nested(kTagZoneClientAuth, l);
	}
	if (!r.spawn_conditions.empty()) {
		NestedList l;
		for (const auto &[id, value] : r.spawn_conditions) {
			Fields e;
			e.Varint(kTagZoneSpawnConditionConditionId, id).SintIf(kTagZoneSpawnConditionValue, value, 0);
			l.Add(kKindZoneSpawnCondition, e);
		}
		f.Nested(kTagZoneSpawnConditions, l);
	}
	PutTimer(f, kTagZoneSpawnConditionMinuteTimer, r.spawn_condition_minute_timer, timer_default::SpawnConditionMinute());
	if (!r.discovered_items.empty()) {
		NestedList l;
		for (uint32 id : r.discovered_items) {
			Fields e;
			e.Varint(kTagZoneDiscoveredItemItemId, id);
			l.Add(kKindZoneDiscoveredItem, e);
		}
		f.Nested(kTagZoneDiscoveredItems, l);
	}
	f.BoolIf(kTagZoneHotzone, r.hotzone, false);
	if (r.reload_generation) {
		f.Varint(kTagZoneReloadGeneration, *r.reload_generation);
	}
	if (!r.reload_done.empty()) {
		std::string packed;
		for (uint64 g : r.reload_done) {
			PutVarint(packed, g);
		}
		f.Bytes(kTagZoneReloadDone, packed);
	}
	return f;
}

namespace {

void PutFreeIds(Fields &f, const std::vector<uint16> &ids)
{
	if (ids.empty()) {
		return;
	}
	std::string packed;
	for (uint16 id : ids) {
		PutVarint(packed, id);
	}
	f.Bytes(kTagIdsFreeIds, packed);
}

bool GetFreeIds(std::string_view packed, std::vector<uint16> &out, std::string &error)
{
	out.clear();
	std::set<uint16> seen;
	while (!packed.empty()) {
		uint64 v = 0;
		if (!GetVarint(packed, v) || v == 0 || v > 0xFFFF) {
			error = "the free-id queue holds a bad id";
			return false;
		}
		if (!seen.insert(static_cast<uint16>(v)).second) {
			error = "the free-id queue holds id " + std::to_string(v) + " twice";
			return false;
		}
		out.push_back(static_cast<uint16>(v));
	}
	return true;
}

} // namespace

Fields EncodeIds(const IdsRecord &r)
{
	Fields f;
	PutFreeIds(f, r.free_ids);
	f.VarintIf(kTagIdsUidEra, r.uid_era, 0).VarintIf(kTagIdsUidCounter, r.uid_counter, 0);
	PutTimer(f, kTagIdsObjectTimer, r.object_timer, timer_default::EntityObject());
	PutTimer(f, kTagIdsDoorTimer, r.door_timer, timer_default::EntityDoor());
	PutTimer(f, kTagIdsCorpseTimer, r.corpse_timer, timer_default::EntityCorpse());
	PutTimer(f, kTagIdsGroupTimer, r.group_timer, timer_default::EntityGroup());
	PutTimer(f, kTagIdsRaidTimer, r.raid_timer, timer_default::EntityRaid());
	PutTimer(f, kTagIdsTrapTimer, r.trap_timer, timer_default::EntityTrap());
	if (!r.recent_freed.empty()) {
		std::string packed;
		for (const auto &[id, age] : r.recent_freed) {
			PutVarint(packed, id);
			PutVarint(packed, age);
		}
		f.Bytes(kTagIdsRecentFreed, packed);
	}
	return f;
}

Fields EncodeSpawn(const SpawnRecord &r)
{
	Fields f;
	f.BoolIf(kTagSpawnEnabled, r.enabled, true);
	PutTimer(f, kTagSpawnTimer, r.timer, timer_default::Spawn());
	f.Varint(kTagSpawnRespawnS, r.respawn_s)
		.Varint(kTagSpawnVariance, r.variance)
		.VarintIf(kTagSpawnKillCount, r.kill_count, 0)
		.VarintIf(kTagSpawnCurrentNpcId, r.current_npc_id, 0)
		.BoolIf(kTagSpawnNpcUp, r.npc_up, false)
		.BoolIf(kTagSpawnDespawned, r.despawned, false)
		.VarintIf(kTagSpawnNpcEntityId, r.npc_entity_id, 0);
	if (r.npc_uid != 0) {
		f.Fixed64(kTagSpawnNpcUid, r.npc_uid);
	}
	return f;
}

Fields EncodeDoor(const DoorRecord &r)
{
	Fields f;
	f.Varint(kTagDoorEntityId, r.entity_id)
		.Varint(kTagDoorDoorId, r.door_id)
		.Varint(kTagDoorDbId, r.db_id)
		.BoolIf(kTagDoorOpen, r.open, false);
	PutTimer(f, kTagDoorCloseTimer, r.close_timer, timer_default::DoorClose());
	f.BoolIf(kTagDoorTriggered, r.triggered, false).BoolIf(kTagDoorDisableTimer, r.disable_timer, false);
	f.BoolIf(kTagDoorMade, r.made, false);
	if (r.name) {
		f.Bytes(kTagDoorName, *r.name);
	}
	if (r.x) {
		f.Float(kTagDoorX, *r.x);
	}
	if (r.y) {
		f.Float(kTagDoorY, *r.y);
	}
	if (r.z) {
		f.Float(kTagDoorZ, *r.z);
	}
	if (r.heading) {
		f.Float(kTagDoorHeading, *r.heading);
	}
	if (r.size) {
		f.Varint(kTagDoorSize, *r.size);
	}
	if (r.incline) {
		f.Sint(kTagDoorIncline, *r.incline);
	}
	if (r.open_type) {
		f.Varint(kTagDoorOpenType, *r.open_type);
	}
	if (r.invert_state) {
		f.Sint(kTagDoorInvertState, *r.invert_state);
	}
	if (r.lockpick) {
		f.Varint(kTagDoorLockpick, *r.lockpick);
	}
	if (r.key_item) {
		f.Varint(kTagDoorKeyItem, *r.key_item);
	}
	if (r.no_keyring) {
		f.Varint(kTagDoorNoKeyring, *r.no_keyring);
	}
	return f;
}

namespace {

// Floats are compared by bit pattern, as Fields::FloatIf does: -0.0 and a NaN payload count as changes.
bool SameFloat(float a, float b)
{
	uint32 x;
	uint32 y;
	std::memcpy(&x, &a, sizeof(x));
	std::memcpy(&y, &b, sizeof(y));
	return x == y;
}

template <typename T>
void Changed(std::optional<T> &out, const T &now, const T &base, bool all)
{
	if (all || !(now == base)) {
		out = now;
	} else {
		out.reset();
	}
}

void ChangedFloat(std::optional<float> &out, float now, float base, bool all)
{
	if (all || !SameFloat(now, base)) {
		out = now;
	} else {
		out.reset();
	}
}

} // namespace

void DoorChanges(DoorRecord &r, const DoorLook &now, const DoorLook &base, bool made)
{
	r.made = made;
	Changed(r.name, now.name, base.name, made);
	ChangedFloat(r.x, now.x, base.x, made);
	ChangedFloat(r.y, now.y, base.y, made);
	ChangedFloat(r.z, now.z, base.z, made);
	ChangedFloat(r.heading, now.heading, base.heading, made);
	Changed(r.size, now.size, base.size, made);
	Changed(r.incline, now.incline, base.incline, made);
	Changed(r.open_type, now.open_type, base.open_type, made);
	Changed(r.invert_state, now.invert_state, base.invert_state, made);
	Changed(r.lockpick, now.lockpick, base.lockpick, made);
	Changed(r.key_item, now.key_item, base.key_item, made);
	Changed(r.no_keyring, now.no_keyring, base.no_keyring, made);
}

DoorLook DoorLookOf(const DoorRecord &r, const DoorLook &base)
{
	DoorLook l     = base;
	l.name         = r.name.value_or(base.name);
	l.x            = r.x.value_or(base.x);
	l.y            = r.y.value_or(base.y);
	l.z            = r.z.value_or(base.z);
	l.heading      = r.heading.value_or(base.heading);
	l.size         = r.size.value_or(base.size);
	l.incline      = r.incline.value_or(base.incline);
	l.open_type    = r.open_type.value_or(base.open_type);
	l.invert_state = r.invert_state.value_or(base.invert_state);
	l.lockpick     = r.lockpick.value_or(base.lockpick);
	l.key_item     = r.key_item.value_or(base.key_item);
	l.no_keyring   = r.no_keyring.value_or(base.no_keyring);
	return l;
}

MadeDoorPlan PlanMadeDoors(const std::map<uint32, size_t> &saved_made, const std::set<uint32> &saved_content,
	const std::map<uint32, size_t> &live_made, const std::set<uint32> &live_content)
{
	MadeDoorPlan plan;
	std::set<uint32> ids;
	for (const auto &[id, n] : saved_made) {
		ids.insert(id);
	}
	for (const auto &[id, n] : live_made) {
		ids.insert(id);
	}
	for (const uint32 id : ids) {
		const auto   s     = saved_made.find(id);
		const auto   l     = live_made.find(id);
		size_t       saved = s == saved_made.end() ? 0 : s->second;
		const size_t live  = l == live_made.end() ? 0 : l->second;
		if (saved > 0 && live == 0 && live_content.count(id) && !saved_content.count(id)) {
			plan.as_content.insert(id);
			--saved;
		}
		if (live > saved) {
			plan.remove[id] = live - saved;
		} else if (saved > live) {
			plan.make[id] = saved - live;
		}
	}
	return plan;
}

Fields EncodeDroppedItem(const DroppedItemRecord &r)
{
	Fields f;
	f.Varint(kTagDroppedItemEntityId, r.entity_id)
		.VarintIf(kTagDroppedItemGroundId, r.ground_id, 0)
		.Varint(kTagDroppedItemItemId, r.item_id)
		.Float(kTagDroppedItemX, r.x)
		.Float(kTagDroppedItemY, r.y)
		.Float(kTagDroppedItemZ, r.z)
		.Float(kTagDroppedItemHeading, r.heading);
	PutTimer(f, kTagDroppedItemDecayTimer, r.decay_timer, timer_default::DroppedItemDecay());
	if (r.ground_id == 0) {
		f.BytesIf(kTagDroppedItemItemData, r.item_data, {});
	}
	return f;
}

Fields EncodeWorldContainer(const WorldContainerRecord &r)
{
	Fields f;
	f.Varint(kTagWorldContainerObjectId, r.object_id).VarintIf(kTagWorldContainerLastUser, r.last_user, 0);
	return f;
}

WorldContainerPlan PlanWorldContainers(const std::map<uint64, WorldContainerRecord> &saved,
	const std::vector<uint32> &live_object_ids, const std::map<uint32, uint32> &db_stamps)
{
	WorldContainerPlan plan;
	for (uint32 id : live_object_ids) {
		plan.last_user[id] = 0;
	}
	std::set<uint32> not_here;
	for (const auto &[uid, r] : saved) {
		auto it = plan.last_user.find(r.object_id);
		if (it == plan.last_user.end()) {
			not_here.insert(r.object_id);
		} else {
			it->second = r.last_user;
		}
	}
	// the rows' stamp wins over the copy's (review fix): the clear on open decides over those rows
	for (auto &[id, who] : plan.last_user) {
		auto s = db_stamps.find(id);
		if (s != db_stamps.end() && s->second) {
			if (s->second != who) {
				plan.db_wins.push_back(id);
			}
			who = s->second;
		}
	}
	plan.not_here.assign(not_here.begin(), not_here.end());
	return plan;
}

DroppedPairing PairDroppedItems(const std::map<uint64, DroppedItemRecord> &saved, const std::vector<DroppedLive> &live)
{
	DroppedPairing out;
	std::map<uint32, size_t> live_by_ground; // ground id -> position in `live`
	std::map<uint32, std::vector<size_t>> live_by_item; // item id -> positions, entity id order
	for (size_t i = 0; i < live.size(); ++i) {
		if (live[i].ground_id) {
			live_by_ground.emplace(live[i].ground_id, i);
		} else {
			live_by_item[live[i].item_id].push_back(i);
		}
	}
	for (auto &[item, v] : live_by_item) {
		std::stable_sort(v.begin(), v.end(), [&](size_t a, size_t b) { return live[a].entity_id < live[b].entity_id; });
	}
	std::vector<bool> used(live.size(), false);
	std::map<uint32, std::vector<std::pair<uint16, uint64>>> saved_by_item; // item id -> (entity id, uid)
	for (const auto &[uid, r] : saved) {
		if (r.ground_id) {
			auto it = live_by_ground.find(r.ground_id);
			if (it != live_by_ground.end() && !used[it->second]) {
				used[it->second] = true;
				out.pairs.emplace_back(live[it->second].index, uid);
			} else {
				out.saved_only.push_back(uid);
			}
		} else {
			saved_by_item[r.item_id].emplace_back(r.entity_id, uid);
		}
	}
	for (auto &[item, v] : saved_by_item) {
		std::sort(v.begin(), v.end());
		auto lit = live_by_item.find(item);
		size_t n = 0;
		if (lit != live_by_item.end()) {
			for (; n < v.size() && n < lit->second.size(); ++n) {
				used[lit->second[n]] = true;
				out.pairs.emplace_back(live[lit->second[n]].index, v[n].second);
			}
		}
		for (; n < v.size(); ++n) {
			out.saved_only.push_back(v[n].second);
		}
	}
	std::sort(out.saved_only.begin(), out.saved_only.end());
	for (size_t i = 0; i < live.size(); ++i) {
		if (!used[i]) {
			out.live_only.push_back(live[i].index);
		}
	}
	return out;
}

Fields EncodeGroundSpawn(const GroundSpawnRecord &r)
{
	Fields f;
	f.Varint(kTagGroundSpawnEntityId, r.entity_id)
		.Varint(kTagGroundSpawnItemId, r.item_id)
		.Bytes(kTagGroundSpawnName, r.name)
		.Float(kTagGroundSpawnX, r.x)
		.Float(kTagGroundSpawnY, r.y)
		.Float(kTagGroundSpawnZ, r.z)
		.Float(kTagGroundSpawnHeading, r.heading);
	PutTimer(f, kTagGroundSpawnRespawnTimer, r.respawn_timer, timer_default::GroundSpawnRespawn());
	PutTimer(f, kTagGroundSpawnDecayTimer, r.decay_timer, timer_default::GroundSpawnDecay());
	return f;
}

Fields EncodeTrap(const TrapRecord &r)
{
	Fields f;
	f.Varint(kTagTrapEntityId, r.entity_id)
		.Varint(kTagTrapTrapId, r.trap_id)
		.Varint(kTagTrapDbId, r.db_id)
		.Float(kTagTrapX, r.x)
		.Float(kTagTrapY, r.y)
		.Float(kTagTrapZ, r.z);
	PutTimer(f, kTagTrapRespawnTimer, r.respawn_timer, timer_default::TrapRespawn());
	PutTimer(f, kTagTrapCheckAreaTimer, r.check_area_timer, timer_default::TrapCheckArea());
	PutTimer(f, kTagTrapResetTimer, r.reset_timer, timer_default::TrapReset());
	f.BoolIf(kTagTrapDetected, r.detected, false)
		.BoolIf(kTagTrapDisarmed, r.disarmed, false)
		.VarintIf(kTagTrapTimesTriggered, r.times_triggered, 0)
		.VarintIf(kTagTrapCharacterId, r.character_id, 0)
		.FloatIf(kTagTrapMaxZDiff, r.max_z_diff, 0.0f)
		.FloatIf(kTagTrapRadius, r.radius, 0.0f)
		.VarintIf(kTagTrapChance, r.chance, 0)
		.VarintIf(kTagTrapEffect, r.effect, 0)
		.SintIf(kTagTrapEffectValue, r.effect_value, 0)
		.SintIf(kTagTrapEffectValue2, r.effect_value2, 0)
		.VarintIf(kTagTrapSkill, r.skill, 0)
		.VarintIf(kTagTrapLevel, r.level, 0)
		.VarintIf(kTagTrapRespawnTime, r.respawn_time, 0)
		.VarintIf(kTagTrapRespawnVar, r.respawn_var, 0)
		.VarintIf(kTagTrapTriggeredNumber, r.triggered_number, 0)
		.VarintIf(kTagTrapGroup, r.group, 0)
		.BoolIf(kTagTrapDespawnWhenTriggered, r.despawn_when_triggered, false)
		.BoolIf(kTagTrapUndetectable, r.undetectable, false)
		.BytesIf(kTagTrapMessage, r.message, "")
		.VarintIf(kTagTrapTriggerEntityId, r.trigger_entity_id, 0);
	if (r.trigger_uid != 0) {
		f.Fixed64(kTagTrapTriggerUid, r.trigger_uid);
	}
	return f;
}

Fields EncodeArea(const AreaRecord &r)
{
	Fields f;
	f.Sint(kTagAreaId, r.id)
		.Sint(kTagAreaType, r.type)
		.Float(kTagAreaMinX, r.min_x)
		.Float(kTagAreaMaxX, r.max_x)
		.Float(kTagAreaMinY, r.min_y)
		.Float(kTagAreaMaxY, r.max_y)
		.Float(kTagAreaMinZ, r.min_z)
		.Float(kTagAreaMaxZ, r.max_z);
	return f;
}


Fields EncodeProximity(const ProximityRecord &r)
{
	Fields f;
	f.Varint(kTagProximityEntityId, r.entity_id)
		.Float(kTagProximityMinX, r.min_x)
		.Float(kTagProximityMaxX, r.max_x)
		.Float(kTagProximityMinY, r.min_y)
		.Float(kTagProximityMaxY, r.max_y)
		.Float(kTagProximityMinZ, r.min_z)
		.Float(kTagProximityMaxZ, r.max_z)
		.BoolIf(kTagProximitySay, r.say, false)
		.BoolIf(kTagProximitySet, r.set, true);
	return f;
}

namespace {

std::string PackParams(const int32 (&params)[kSpecialAbilityParams])
{
	int n = kSpecialAbilityParams;
	while (n > 0 && params[n - 1] == 0) {
		--n;
	}
	std::string packed;
	for (int i = 0; i < n; ++i) {
		PutVarint(packed, ZigZag(params[i]));
	}
	return packed;
}

bool UnpackParams(std::string_view packed, int32 (&params)[kSpecialAbilityParams], std::string &error)
{
	for (auto &p : params) {
		p = 0;
	}
	int i = 0;
	while (!packed.empty()) {
		uint64 v = 0;
		if (i >= kSpecialAbilityParams || !GetVarint(packed, v)) {
			error = "a special ability has a bad parameter list";
			return false;
		}
		params[i++] = static_cast<int32>(UnZigZag(v));
	}
	return true;
}

} // namespace

Fields EncodeNpc(const NpcRecord &r)
{
	Fields f;
	f.Varint(kTagNpcEntityId, r.entity_id)
		.Varint(kTagNpcNpcTypeId, r.npc_type_id)
		.VarintIf(kTagNpcSpawn2Id, r.spawn2_id, 0)
		.VarintIf(kTagNpcSpawngroupId, r.spawngroup_id, 0)
		.Bytes(kTagNpcName, r.name);
	if (r.last_name) {
		f.Bytes(kTagNpcLastName, *r.last_name);
	}
	f.Float(kTagNpcX, r.x).Float(kTagNpcY, r.y).Float(kTagNpcZ, r.z).Float(kTagNpcHeading, r.heading);
	if (r.hp) {
		f.Sint(kTagNpcHp, *r.hp);
	}
	if (r.mana) {
		f.Sint(kTagNpcMana, *r.mana);
	}
	if (r.level) {
		f.Varint(kTagNpcLevel, *r.level);
	}
	if (r.race) {
		f.Varint(kTagNpcRace, *r.race);
	}
	if (r.gender) {
		f.Varint(kTagNpcGender, *r.gender);
	}
	if (r.texture) {
		f.Varint(kTagNpcTexture, *r.texture);
	}
	if (r.helm_texture) {
		f.Varint(kTagNpcHelmTexture, *r.helm_texture);
	}
	if (r.size) {
		f.Float(kTagNpcSize, *r.size);
	}
	f.VarintIf(kTagNpcAppearance, r.appearance, 0)
		.BoolIf(kTagNpcInvulnerable, r.invulnerable, false)
		.BoolIf(kTagNpcTargetable, r.targetable, true)
		.VarintIf(kTagNpcCopper, r.copper, 0)
		.VarintIf(kTagNpcSilver, r.silver, 0)
		.VarintIf(kTagNpcGold, r.gold, 0)
		.VarintIf(kTagNpcPlatinum, r.platinum, 0);
	if (!r.loot_items.empty()) {
		NestedList l;
		for (const auto &i : r.loot_items) {
			Fields e;
			e.Varint(kTagNpcLootItemItemId, i.item_id)
				.VarintIf(kTagNpcLootItemCharges, i.charges, 0)
				.SintIf(kTagNpcLootItemEquipSlot, i.equip_slot, -1)
				.VarintIf(kTagNpcLootItemLootslot, i.lootslot, 0)
				.VarintIf(kTagNpcLootItemAug1, i.aug[0], 0)
				.VarintIf(kTagNpcLootItemAug2, i.aug[1], 0)
				.VarintIf(kTagNpcLootItemAug3, i.aug[2], 0)
				.VarintIf(kTagNpcLootItemAug4, i.aug[3], 0)
				.VarintIf(kTagNpcLootItemAug5, i.aug[4], 0)
				.VarintIf(kTagNpcLootItemAug6, i.aug[5], 0)
				.BoolIf(kTagNpcLootItemAttuned, i.attuned, false)
				.BytesIf(kTagNpcLootItemCustomData, i.custom_data, "")
				.VarintIf(kTagNpcLootItemOrnamentIcon, i.ornament_icon, 0)
				.VarintIf(kTagNpcLootItemOrnamentIdfile, i.ornament_idfile, 0)
				.VarintIf(kTagNpcLootItemOrnamentHeroModel, i.ornament_hero_model, 0)
				.VarintIf(kTagNpcLootItemTrivialMinLevel, i.trivial_min_level, 0)
				.VarintIf(kTagNpcLootItemTrivialMaxLevel, i.trivial_max_level, 0)
				.VarintIf(kTagNpcLootItemNpcMinLevel, i.npc_min_level, 0)
				.VarintIf(kTagNpcLootItemNpcMaxLevel, i.npc_max_level, 0)
				.VarintIf(kTagNpcLootItemLootdropId, i.lootdrop_id, 0);
			l.Add(kKindNpcLootItem, e);
		}
		f.Nested(kTagNpcLootItems, l);
	}
	if (!r.entity_variables.empty()) {
		NestedList l;
		for (const auto &[name, value] : r.entity_variables) {
			Fields e;
			e.Bytes(kTagNpcEntityVariableName, name).Bytes(kTagNpcEntityVariableValue, value);
			l.Add(kKindNpcEntityVariable, e);
		}
		f.Nested(kTagNpcEntityVariables, l);
	}
	if (!r.special_abilities.empty()) {
		NestedList l;
		for (const auto &a : r.special_abilities) {
			Fields e;
			e.Varint(kTagNpcSpecialAbilityAbility, static_cast<uint32>(a.ability))
				.SintIf(kTagNpcSpecialAbilityLevel, a.level, 0);
			const std::string packed = PackParams(a.params);
			if (!packed.empty()) {
				e.Bytes(kTagNpcSpecialAbilityParams, packed);
			}
			l.Add(kKindNpcSpecialAbility, e);
		}
		f.Nested(kTagNpcSpecialAbilities, l);
	}
	f.BoolIf(kTagNpcTrapTrigger, r.trap_trigger, false);
	f.VarintIf(kTagNpcRolledLevel, r.rolled_level, 0);
	if (r.type_hash != 0) {
		f.Fixed64(kTagNpcTypeHash, r.type_hash);
	}
	return f;
}

// ---------------------------------------------------------------------------------------------------------------------
// Special abilities and overrides

bool SpecialAbilityRecord::Zero() const
{
	if (level != 0) {
		return false;
	}
	for (int32 p : params) {
		if (p != 0) {
			return false;
		}
	}
	return true;
}

namespace {

bool IsNumberText(const std::string &s)
{
	return Strings::IsNumber(s);
}

} // namespace

SpecialAbilityTable ParseSpecialAbilities(std::string_view text)
{
	if (text.empty()) {
		return {};
	}
	// Mob::ProcessSpecialAbilities (zone/mob.cpp), step for step, into a table instead of a mob.
	int32 levels[kSpecialAbilityMax] = {};
	int32 params[kSpecialAbilityMax][kSpecialAbilityParams] = {};
	auto set_level = [&](int ability, int value) {
		if (ability >= 0 && ability < kSpecialAbilityMax) {
			levels[ability] = value;
		}
	};
	for (const auto &s : Strings::Split(std::string(text), '^')) {
		const auto sub = Strings::Split(s, ',');
		if (sub.size() < 2 || !IsNumberText(sub[0]) || !IsNumberText(sub[1])) {
			continue;
		}
		const int ability = Strings::ToInt(sub[0]);
		const int value   = Strings::ToInt(sub[1]);
		set_level(ability, value);
		if (ability == 7 /* SpecialAbility::QuadrupleAttack */ && value > 0) {
			set_level(6 /* SpecialAbility::TripleAttack */, 1);
		}
		for (size_t i = 2, p = 0; i < sub.size(); ++i, ++p) {
			if (p >= static_cast<size_t>(kSpecialAbilityParams)) {
				break;
			}
			if (IsNumberText(sub[i]) && ability >= 0 && ability < kSpecialAbilityMax) {
				params[ability][p] = Strings::ToInt(sub[i]);
			}
		}
	}
	SpecialAbilityTable out;
	for (int a = 0; a < kSpecialAbilityMax; ++a) {
		SpecialAbilityRecord r;
		r.ability = a;
		r.level   = levels[a];
		for (int p = 0; p < kSpecialAbilityParams; ++p) {
			r.params[p] = params[a][p];
		}
		if (!r.Zero()) {
			out[a] = r;
		}
	}
	return out;
}

std::vector<SpecialAbilityRecord> DiffSpecialAbilities(const SpecialAbilityTable &type, const SpecialAbilityTable &live)
{
	std::vector<SpecialAbilityRecord> out;
	std::set<int32> abilities;
	for (const auto &[a, r] : type) {
		abilities.insert(a);
	}
	for (const auto &[a, r] : live) {
		abilities.insert(a);
	}
	for (int32 a : abilities) {
		auto it = type.find(a);
		auto il = live.find(a);
		SpecialAbilityRecord now;
		now.ability = a;
		if (il != live.end()) {
			now = il->second;
		}
		if (it != type.end() && it->second == now) {
			continue;
		}
		if (it == type.end() && now.Zero()) {
			continue;
		}
		out.push_back(now);
	}
	return out;
}

SpecialAbilityTable ApplySpecialAbilities(SpecialAbilityTable type, const std::vector<SpecialAbilityRecord> &diff)
{
	for (const auto &r : diff) {
		if (r.Zero()) {
			type.erase(r.ability);
		} else {
			type[r.ability] = r;
		}
	}
	return type;
}

std::map<std::string, std::string> NpcOverrides(const std::map<std::string, std::string> &vars)
{
	static const std::string prefix = "modify_stat_";
	std::map<std::string, std::string> out;
	for (auto it = vars.lower_bound(prefix); it != vars.end() && it->first.compare(0, prefix.size(), prefix) == 0;
		++it) {
		out[it->first.substr(prefix.size())] = it->second;
	}
	return out;
}

// ---------------------------------------------------------------------------------------------------------------------
// Matching NPCs for a load in place

NpcMatch MatchNpcs(const std::vector<NpcLive> &live, const std::map<uint64, NpcRecord> &records)
{
	NpcMatch m;
	std::vector<bool> live_used(live.size(), false);
	std::set<uint64>  rec_used;
	std::vector<std::pair<size_t, uint64>> pairs;

	auto ordinary = [](const NpcRecord &r) { return !r.trap_trigger; };

	// 1. The same uid.
	std::map<uint64, size_t> by_uid;
	for (size_t i = 0; i < live.size(); ++i) {
		by_uid[live[i].uid] = i;
	}
	for (const auto &[uid, r] : records) {
		if (!ordinary(r)) {
			continue;
		}
		auto it = by_uid.find(uid);
		if (it != by_uid.end() && !live_used[it->second]) {
			live_used[it->second] = true;
			rec_used.insert(uid);
			pairs.emplace_back(it->second, uid);
		}
	}

	// 2. A spawn-linked record to the NPC its spawn point holds here.
	std::map<uint32, size_t> by_spawn;
	for (size_t i = 0; i < live.size(); ++i) {
		if (!live_used[i] && live[i].spawn2_id != 0) {
			by_spawn.emplace(live[i].spawn2_id, i);
		}
	}
	for (const auto &[uid, r] : records) {
		if (!ordinary(r) || rec_used.count(uid) || r.spawn2_id == 0) {
			continue;
		}
		auto it = by_spawn.find(r.spawn2_id);
		if (it != by_spawn.end() && !live_used[it->second]) {
			live_used[it->second] = true;
			rec_used.insert(uid);
			pairs.emplace_back(it->second, uid);
		}
	}

	// 3. The unlinked records to the unlinked NPCs of the same type and type hash (an NPC on its own type data pairs
	// only with one on the same data), in entity id order on both sides.
	using TypeKey = std::pair<uint32, uint64>;
	std::map<TypeKey, std::vector<size_t>> live_by_type;
	for (size_t i = 0; i < live.size(); ++i) {
		if (!live_used[i] && live[i].spawn2_id == 0) {
			live_by_type[TypeKey{live[i].npc_type_id, live[i].type_hash}].push_back(i);
		}
	}
	std::map<TypeKey, std::vector<std::pair<uint16, uint64>>> rec_by_type;
	for (const auto &[uid, r] : records) {
		if (ordinary(r) && !rec_used.count(uid) && r.spawn2_id == 0) {
			rec_by_type[TypeKey{r.npc_type_id, r.type_hash}].emplace_back(r.entity_id, uid);
		}
	}
	for (auto &[type, recs] : rec_by_type) {
		std::sort(recs.begin(), recs.end());
		auto it = live_by_type.find(type);
		if (it == live_by_type.end()) {
			continue;
		}
		auto &ls = it->second;
		std::sort(ls.begin(), ls.end(), [&](size_t a, size_t b) { return live[a].entity_id < live[b].entity_id; });
		for (size_t k = 0; k < recs.size() && k < ls.size(); ++k) {
			live_used[ls[k]] = true;
			rec_used.insert(recs[k].second);
			pairs.emplace_back(ls[k], recs[k].second);
		}
	}

	// A pair of another type or type data, another level roll, or whose overrides differ, is rebuilt: the NPC goes,
	// the record's is made (the rolled stats and overrides come out of the record's roll and overrides only).
	for (const auto &[i, uid] : pairs) {
		const NpcRecord &r = records.at(uid);
		if (live[i].npc_type_id != r.npc_type_id || live[i].type_hash != r.type_hash ||
			live[i].rolled_level != r.rolled_level || live[i].overrides != NpcOverrides(r.entity_variables)) {
			live_used[i] = false;
			rec_used.erase(uid);
			continue;
		}
		m.pairs.emplace_back(i, uid);
	}
	std::sort(m.pairs.begin(), m.pairs.end(), [](const auto &a, const auto &b) { return a.second < b.second; });
	for (size_t i = 0; i < live.size(); ++i) {
		if (!live_used[i]) {
			m.remove.push_back(i);
		}
	}
	for (const auto &[uid, r] : records) {
		if (ordinary(r) && !rec_used.count(uid)) {
			m.create.push_back(uid);
		}
	}
	return m;
}

// ---------------------------------------------------------------------------------------------------------------------
// The builder

void StateBuilder::Add(uint16 section, uint64 uid, uint32 kind, const Fields &fields)
{
	if (!fields.ok()) {
		error_ = "section " + SectionName(section) + " uid " + std::to_string(uid) + ": fields out of order";
		return;
	}
	auto &records = sections_[section];
	if (records.count(uid)) {
		error_ = "section " + SectionName(section) + " uid " + std::to_string(uid) + " added twice";
	}
	records[uid] = Entry{kind, fields.bytes()};
	digest_.Upsert(section, uid, kind, fields.bytes());
}

std::string StateBuilder::Finish(Header header, std::string &error, bool compress, int level) const
{
	if (!error_.empty()) {
		error = error_;
		return {};
	}
	header.delta        = false;
	header.base_seq     = 0;
	header.state_digest = digest_.digest();
	header.record_count = digest_.count();
	BlobWriter w(header);
	for (const auto &[id, records] : sections_) {
		w.BeginSection(id);
		for (const auto &[uid, e] : records) {
			w.UpsertRaw(uid, e.kind, e.fields);
		}
		w.EndSection();
	}
	std::string blob = w.Finish(compress, level);
	if (blob.empty()) {
		error = w.error();
	}
	return blob;
}

// ---------------------------------------------------------------------------------------------------------------------
// Ids during a load

IdRekeyPlan::IdRekeyPlan(std::vector<uint16> queue_now) : free_(queue_now.begin(), queue_now.end()),
	queue_now_(std::move(queue_now))
{
}

bool IdRekeyPlan::Take(uint16 cur, uint16 want, bool &held)
{
	held = false;
	if (want == 0 || cur == want) {
		return false;
	}
	if (!free_.count(want)) {
		held = true;
		return false;
	}
	free_.erase(want);
	free_.insert(cur);
	freed_.push_back(cur);
	return true;
}

std::vector<uint16> IdRekeyPlan::BuildQueue(const std::vector<uint16> &saved_free, size_t &held_saved) const
{
	std::vector<uint16> order;
	std::set<uint16>    used;
	held_saved = 0;
	auto add = [&](uint16 id) {
		if (free_.count(id) && used.insert(id).second) {
			order.push_back(id);
		}
	};
	for (uint16 id : saved_free) {
		if (!free_.count(id)) {
			++held_saved;
		}
		add(id);
	}
	for (uint16 id : queue_now_) {
		add(id);
	}
	for (uint16 id : freed_) {
		add(id);
	}
	for (uint16 id : free_) { // none left by the three above; kept so the queue holds every free id whatever happens
		add(id);
	}
	return order;
}

bool IdRekeyPlan::Claim(uint16 id)
{
	if (id == 0 || !free_.count(id)) {
		return false;
	}
	free_.erase(id);
	return true;
}

void IdRekeyPlan::Release(uint16 id)
{
	if (id != 0 && free_.insert(id).second) {
		freed_.push_back(id);
	}
}

uint16 IdRekeyPlan::ClaimAny()
{
	for (uint16 id : queue_now_) {
		if (Claim(id)) {
			return id;
		}
	}
	for (uint16 id : freed_) {
		if (Claim(id)) {
			return id;
		}
	}
	return 0;
}

std::vector<IdRekeyPlan::Result> IdRekeyPlan::Assign(const std::vector<Request> &requests)
{
	std::vector<Result> out(requests.size());
	for (const auto &r : requests) {
		Release(r.cur);
	}
	for (size_t i = 0; i < requests.size(); ++i) {
		if (Claim(requests[i].want)) {
			out[i] = Result{requests[i].want, Got::kWanted};
		}
	}
	for (size_t i = 0; i < requests.size(); ++i) {
		if (out[i].got == Got::kWanted) {
			continue;
		}
		if (Claim(requests[i].cur)) {
			out[i] = Result{requests[i].cur, Got::kKept};
		} else if (const uint16 id = ClaimAny()) {
			out[i] = Result{id, Got::kOther};
		}
	}
	return out;
}

UidCursor UidCursorAfterLoad(UidCursor now, UidCursor saved)
{
	if (saved.era == now.era) {
		now.counter = std::max(now.counter, saved.counter);
	}
	return now;
}

void AddZoneLevel(StateBuilder &b, const ZoneLevelState &s)
{
	b.Add(kSectionZone, 0, kKindZone, EncodeZone(s.zone));
	b.Add(kSectionIds, 0, kKindIds, EncodeIds(s.ids));
	for (const auto &[uid, r] : s.spawns) {
		b.Add(kSectionSpawns, uid, kKindSpawn, EncodeSpawn(r));
	}
	for (const auto &[uid, r] : s.doors) {
		b.Add(kSectionDoors, uid, kKindDoor, EncodeDoor(r));
	}
	for (const auto &[uid, r] : s.ground_spawns) {
		b.Add(kSectionObjects, uid, kKindGroundSpawn, EncodeGroundSpawn(r));
	}
	for (const auto &[uid, r] : s.dropped_items) {
		b.Add(kSectionObjects, uid, kKindDroppedItem, EncodeDroppedItem(r));
	}
	// Written at minor 2 (schema.h) even when empty: it speaks for world containers' last users (slice WC).
	b.Touch(kSectionObjects);
	for (const auto &[uid, r] : s.world_containers) {
		b.Add(kSectionObjects, uid, kKindWorldContainer, EncodeWorldContainer(r));
	}
	for (const auto &[uid, r] : s.traps) {
		b.Add(kSectionTraps, uid, kKindTrap, EncodeTrap(r));
	}
	for (const auto &[uid, r] : s.areas) {
		b.Add(kSectionTraps, uid, kKindArea, EncodeArea(r));
	}
	for (const auto &[uid, r] : s.npcs) {
		b.Add(kSectionNpcs, uid, kKindNpc, EncodeNpc(r));
	}
	for (const auto &[uid, r] : s.proximities) {
		b.Add(kSectionTraps, uid, kKindProximity, EncodeProximity(r));
	}
}

// ---------------------------------------------------------------------------------------------------------------------
// Decoders

namespace {

bool DecodeZone(const FieldView &v, ZoneRecord &r, std::string &error)
{
	r = ZoneRecord{};
	std::vector<FieldView> list;

	if (!ParseNested(v, kTagZoneVariables, kKindZoneVariable, list, error)) {
		return false;
	}
	for (const auto &e : list) {
		r.variables[std::string(e.Bytes(kTagZoneVariableName))] = std::string(e.Bytes(kTagZoneVariableValue));
		if (!WireOk(e, "zone variable", error)) {
			return false;
		}
	}

	std::vector<FieldView::NestedRecord> raw;
	if (!v.Nested(kTagZoneTimers, raw)) {
		error = "zone timers are not a nested list";
		return false;
	}
	for (const auto &rec : raw) {
		if (rec.kind != kKindZoneTimer) {
			error = "a zone timer has kind " + std::to_string(rec.kind);
			return false;
		}
		FieldView e;
		if (!e.Parse(rec.fields, error, 1)) {
			return false;
		}
		NamedTimer t;
		t.name = std::string(e.Bytes(kTagZoneTimerName));
		std::string_view tf;
		if (!e.Has(kTagZoneTimerTimer) || !GetNestedOne(e, kTagZoneTimerTimer, kKindTimer, tf, error) ||
			!ReadTimerRecord(tf, TimerState{}, t.timer, error)) {
			if (error.empty()) {
				error = "zone timer " + t.name + " has no timer";
			}
			return false;
		}
		if (!WireOk(e, "zone timer", error)) {
			return false;
		}
		r.timers.push_back(std::move(t));
	}

	if (!ParseNested(v, kTagZonePausedTimers, kKindZonePausedTimer, list, error)) {
		return false;
	}
	for (const auto &e : list) {
		r.paused_timers.push_back(PausedTimer{
			std::string(e.Bytes(kTagZonePausedTimerName)),
			static_cast<uint32>(e.U(kTagZonePausedTimerRemainingMs))
		});
		if (!WireOk(e, "paused timer", error)) {
			return false;
		}
	}

	if (!ParseNested(v, kTagZoneSignals, kKindZoneSignal, list, error)) {
		return false;
	}
	for (const auto &e : list) {
		r.signals.push_back(static_cast<int32>(e.S(kTagZoneSignalSignal)));
		if (!WireOk(e, "signal", error)) {
			return false;
		}
	}

	r.eq_hour           = static_cast<uint8>(v.U(kTagZoneEqHour));
	r.eq_minute         = static_cast<uint8>(v.U(kTagZoneEqMinute));
	r.eq_day            = static_cast<uint8>(v.U(kTagZoneEqDay));
	r.eq_month          = static_cast<uint8>(v.U(kTagZoneEqMonth));
	r.eq_year           = static_cast<uint32>(v.U(kTagZoneEqYear));
	r.eq_start_real     = v.S(kTagZoneEqStartReal);
	r.eq_timezone       = static_cast<int32>(v.S(kTagZoneEqTimezone));
	r.weather           = static_cast<uint8>(v.U(kTagZoneWeather));
	r.weather_intensity = static_cast<uint8>(v.U(kTagZoneWeatherIntensity));
	r.weather_next      = v.S(kTagZoneWeatherNext);

	if (!DecodeOptionalTimer(v, kTagZoneWeatherTimer, r.weather_timer, error) ||
		!DecodeOptionalTimer(v, kTagZoneInstanceTimer, r.instance_timer, error) ||
		!DecodeOptionalTimer(v, kTagZoneInstanceShutdownTimer, r.instance_shutdown_timer, error) ||
		!DecodeOptionalTimer(v, kTagZoneInstanceWarningTimer, r.instance_warning_timer, error) ||
		!DecodeTimer(v, kTagZoneAutoshutdownTimer, timer_default::ZoneAutoshutdown(), r.autoshutdown_timer, error) ||
		!DecodeTimer(v, kTagZoneClientauthTimer, timer_default::ZoneClientAuth(), r.clientauth_timer, error) ||
		!DecodeTimer(v, kTagZoneInitgridsTimer, timer_default::ZoneInitGrids(), r.initgrids_timer, error) ||
		!DecodeTimer(v, kTagZoneQglobalPurgeTimer, timer_default::ZoneQGlobalPurge(), r.qglobal_purge_timer, error) ||
		!DecodeTimer(v, kTagZoneSpawn2Timer, timer_default::ZoneSpawn2(), r.spawn2_timer, error) ||
		!DecodeTimer(v, kTagZoneHotReloadTimer, timer_default::ZoneHotReload(), r.hot_reload_timer, error) ||
		!DecodeTimer(v, kTagZoneFellowshipTimer, timer_default::ZoneFellowship(), r.fellowship_timer, error) ||
		!DecodeTimer(v, kTagZoneFellowshipBuffTimer, timer_default::ZoneFellowshipBuff(), r.fellowship_buff_timer, error) ||
		!DecodeTimer(v, kTagZoneMobSettleTimer, timer_default::ZoneMobSettle(), r.mob_settle_timer, error)) {
		return false;
	}
	r.settle_old_client_count = static_cast<uint32>(v.U(kTagZoneSettleOldClientCount));

	if (!ParseNested(v, kTagZoneClientAuth, kKindZoneClientAuth, list, error)) {
		return false;
	}
	for (const auto &e : list) {
		ClientAuth a;
		a.ip                 = static_cast<uint32>(e.U(kTagZoneClientAuthIp));
		a.wid                = static_cast<uint32>(e.U(kTagZoneClientAuthWid));
		a.account_id         = static_cast<uint32>(e.U(kTagZoneClientAuthAccountId));
		a.admin              = static_cast<int16>(e.S(kTagZoneClientAuthAdmin));
		a.character_id       = static_cast<uint32>(e.U(kTagZoneClientAuthCharacterId));
		a.ls_id              = static_cast<uint32>(e.U(kTagZoneClientAuthLsId));
		a.tells_off          = e.B(kTagZoneClientAuthTellsOff);
		a.character_name     = std::string(e.Bytes(kTagZoneClientAuthCharacterName));
		a.ls_key             = std::string(e.Bytes(kTagZoneClientAuthLsKey));
		a.stale              = e.B(kTagZoneClientAuthStale);
		a.hailstone_protocol = static_cast<uint16>(e.U(kTagZoneClientAuthHailstoneProtocol));
		a.hailstone_caps     = static_cast<uint32>(e.U(kTagZoneClientAuthHailstoneCaps));
		a.hailstone_content  = static_cast<uint32>(e.U(kTagZoneClientAuthHailstoneContent));
		a.hailstone_zoning   = e.B(kTagZoneClientAuthHailstoneZoning);
		a.hailstone_session  = e.Fixed64(kTagZoneClientAuthHailstoneSession);
		a.hailstone_local    = e.B(kTagZoneClientAuthHailstoneLocal);
		if (!WireOk(e, "client auth", error)) {
			return false;
		}
		r.client_auth.push_back(std::move(a));
	}

	if (!ParseNested(v, kTagZoneSpawnConditions, kKindZoneSpawnCondition, list, error)) {
		return false;
	}
	for (const auto &e : list) {
		r.spawn_conditions[static_cast<uint16>(e.U(kTagZoneSpawnConditionConditionId))] =
			static_cast<int16>(e.S(kTagZoneSpawnConditionValue));
		if (!WireOk(e, "spawn condition", error)) {
			return false;
		}
	}
	if (!DecodeTimer(v, kTagZoneSpawnConditionMinuteTimer, timer_default::SpawnConditionMinute(),
		r.spawn_condition_minute_timer, error)) {
		return false;
	}

	if (!ParseNested(v, kTagZoneDiscoveredItems, kKindZoneDiscoveredItem, list, error)) {
		return false;
	}
	for (const auto &e : list) {
		r.discovered_items.push_back(static_cast<uint32>(e.U(kTagZoneDiscoveredItemItemId)));
		if (!WireOk(e, "discovered item", error)) {
			return false;
		}
	}
	r.hotzone = v.B(kTagZoneHotzone);
	if (v.Has(kTagZoneReloadGeneration)) {
		r.reload_generation = v.U(kTagZoneReloadGeneration);
	}
	r.reload_done.clear();
	for (auto packed = v.Bytes(kTagZoneReloadDone); !packed.empty();) {
		uint64 g = 0;
		if (!GetVarint(packed, g)) {
			error = "zone: a truncated reload_done";
			return false;
		}
		r.reload_done.push_back(g);
	}
	return WireOk(v, "zone", error);
}

bool DecodeIds(const FieldView &v, IdsRecord &r, std::string &error)
{
	r = IdsRecord{};
	if (!GetFreeIds(v.Bytes(kTagIdsFreeIds), r.free_ids, error)) {
		return false;
	}
	r.uid_era     = static_cast<uint32>(v.U(kTagIdsUidEra));
	r.uid_counter = static_cast<uint32>(v.U(kTagIdsUidCounter));
	for (std::string_view packed = v.Bytes(kTagIdsRecentFreed); !packed.empty();) {
		uint64 id = 0, age = 0;
		if (!GetVarint(packed, id) || id == 0 || id > 0xFFFF || !GetVarint(packed, age) || age > 0xFFFFFFFFull) {
			error = "the recently freed ids hold a bad entry";
			return false;
		}
		r.recent_freed.emplace_back(static_cast<uint16>(id), static_cast<uint32>(age));
	}
	return DecodeTimer(v, kTagIdsObjectTimer, timer_default::EntityObject(), r.object_timer, error) &&
		DecodeTimer(v, kTagIdsDoorTimer, timer_default::EntityDoor(), r.door_timer, error) &&
		DecodeTimer(v, kTagIdsCorpseTimer, timer_default::EntityCorpse(), r.corpse_timer, error) &&
		DecodeTimer(v, kTagIdsGroupTimer, timer_default::EntityGroup(), r.group_timer, error) &&
		DecodeTimer(v, kTagIdsRaidTimer, timer_default::EntityRaid(), r.raid_timer, error) &&
		DecodeTimer(v, kTagIdsTrapTimer, timer_default::EntityTrap(), r.trap_timer, error) &&
		WireOk(v, "ids", error);
}

bool DecodeSpawn(uint64 uid, const FieldView &v, SpawnRecord &r, std::string &error)
{
	r = SpawnRecord{};
	if ((uid & ~0xFFFFFFFFull) != ContentUid(kKindSpawn, 0)) {
		error = "spawn record with uid " + std::to_string(uid) + " is not a spawn point's";
		return false;
	}
	r.spawn2_id      = static_cast<uint32>(uid & 0xFFFFFFFFull);
	r.enabled        = v.B(kTagSpawnEnabled, true);
	r.respawn_s      = static_cast<uint32>(v.U(kTagSpawnRespawnS));
	r.variance       = static_cast<uint32>(v.U(kTagSpawnVariance));
	r.kill_count     = static_cast<uint32>(v.U(kTagSpawnKillCount));
	r.current_npc_id = static_cast<uint32>(v.U(kTagSpawnCurrentNpcId));
	r.npc_up         = v.B(kTagSpawnNpcUp);
	r.despawned      = v.B(kTagSpawnDespawned);
	r.npc_entity_id  = static_cast<uint16>(v.U(kTagSpawnNpcEntityId));
	r.npc_uid        = v.Fixed64(kTagSpawnNpcUid);
	return DecodeTimer(v, kTagSpawnTimer, timer_default::Spawn(), r.timer, error) && WireOk(v, "spawn", error);
}

bool DecodeDoor(const FieldView &v, DoorRecord &r, std::string &error)
{
	r = DoorRecord{};
	r.entity_id     = static_cast<uint16>(v.U(kTagDoorEntityId));
	r.door_id       = static_cast<uint32>(v.U(kTagDoorDoorId));
	r.db_id         = static_cast<uint32>(v.U(kTagDoorDbId));
	r.open          = v.B(kTagDoorOpen);
	r.triggered     = v.B(kTagDoorTriggered);
	r.disable_timer = v.B(kTagDoorDisableTimer);
	r.made          = v.B(kTagDoorMade);
	if (v.Has(kTagDoorName)) {
		r.name = std::string(v.Bytes(kTagDoorName));
	}
	auto opt_f = [&v](uint32 tag, std::optional<float> &out) {
		if (v.Has(tag)) {
			out = v.F(tag);
		}
	};
	auto opt_u = [&v](uint32 tag, std::optional<uint32> &out) {
		if (v.Has(tag)) {
			out = static_cast<uint32>(v.U(tag));
		}
	};
	auto opt_s = [&v](uint32 tag, std::optional<int32> &out) {
		if (v.Has(tag)) {
			out = static_cast<int32>(v.S(tag));
		}
	};
	opt_f(kTagDoorX, r.x);
	opt_f(kTagDoorY, r.y);
	opt_f(kTagDoorZ, r.z);
	opt_f(kTagDoorHeading, r.heading);
	opt_u(kTagDoorSize, r.size);
	opt_s(kTagDoorIncline, r.incline);
	opt_u(kTagDoorOpenType, r.open_type);
	opt_s(kTagDoorInvertState, r.invert_state);
	opt_u(kTagDoorLockpick, r.lockpick);
	opt_u(kTagDoorKeyItem, r.key_item);
	opt_u(kTagDoorNoKeyring, r.no_keyring);
	return DecodeTimer(v, kTagDoorCloseTimer, timer_default::DoorClose(), r.close_timer, error) &&
		WireOk(v, "door", error);
}

bool DecodeGroundSpawn(const FieldView &v, GroundSpawnRecord &r, std::string &error)
{
	r = GroundSpawnRecord{};
	r.entity_id = static_cast<uint16>(v.U(kTagGroundSpawnEntityId));
	r.item_id   = static_cast<uint32>(v.U(kTagGroundSpawnItemId));
	r.name      = std::string(v.Bytes(kTagGroundSpawnName));
	r.x         = v.F(kTagGroundSpawnX);
	r.y         = v.F(kTagGroundSpawnY);
	r.z         = v.F(kTagGroundSpawnZ);
	r.heading   = v.F(kTagGroundSpawnHeading);
	return DecodeTimer(v, kTagGroundSpawnRespawnTimer, timer_default::GroundSpawnRespawn(), r.respawn_timer, error) &&
		DecodeTimer(v, kTagGroundSpawnDecayTimer, timer_default::GroundSpawnDecay(), r.decay_timer, error) &&
		WireOk(v, "ground spawn", error);
}

bool DecodeDroppedItem(const FieldView &v, DroppedItemRecord &r, std::string &error)
{
	r = DroppedItemRecord{};
	r.entity_id = static_cast<uint16>(v.U(kTagDroppedItemEntityId));
	r.ground_id = static_cast<uint32>(v.U(kTagDroppedItemGroundId));
	r.item_id   = static_cast<uint32>(v.U(kTagDroppedItemItemId));
	r.x         = v.F(kTagDroppedItemX);
	r.y         = v.F(kTagDroppedItemY);
	r.z         = v.F(kTagDroppedItemZ);
	r.heading   = v.F(kTagDroppedItemHeading);
	r.item_data = std::string(v.Bytes(kTagDroppedItemItemData));
	if (r.ground_id != 0 && !r.item_data.empty()) {
		error = "a dropped item has both a ground item id and item data";
		return false;
	}
	return DecodeTimer(v, kTagDroppedItemDecayTimer, timer_default::DroppedItemDecay(), r.decay_timer, error) &&
		WireOk(v, "dropped item", error);
}

bool DecodeWorldContainer(uint64 uid, const FieldView &v, WorldContainerRecord &r, std::string &error)
{
	r = WorldContainerRecord{};
	r.object_id = static_cast<uint32>(v.U(kTagWorldContainerObjectId));
	r.last_user = static_cast<uint32>(v.U(kTagWorldContainerLastUser));
	if (r.object_id == 0 || uid != WorldContainerUid(r.object_id)) {
		error = "a world container's uid does not match its object id";
		return false;
	}
	return WireOk(v, "world container", error);
}

bool DecodeTrap(const FieldView &v, TrapRecord &r, std::string &error)
{
	r = TrapRecord{};
	r.entity_id              = static_cast<uint16>(v.U(kTagTrapEntityId));
	r.trap_id                = static_cast<uint32>(v.U(kTagTrapTrapId));
	r.db_id                  = static_cast<uint32>(v.U(kTagTrapDbId));
	r.x                      = v.F(kTagTrapX);
	r.y                      = v.F(kTagTrapY);
	r.z                      = v.F(kTagTrapZ);
	r.detected               = v.B(kTagTrapDetected);
	r.disarmed               = v.B(kTagTrapDisarmed);
	r.times_triggered        = static_cast<uint32>(v.U(kTagTrapTimesTriggered));
	r.character_id           = static_cast<uint32>(v.U(kTagTrapCharacterId));
	r.max_z_diff             = v.F(kTagTrapMaxZDiff);
	r.radius                 = v.F(kTagTrapRadius);
	r.chance                 = static_cast<uint32>(v.U(kTagTrapChance));
	r.effect                 = static_cast<uint32>(v.U(kTagTrapEffect));
	r.effect_value           = static_cast<int32>(v.S(kTagTrapEffectValue));
	r.effect_value2          = static_cast<int32>(v.S(kTagTrapEffectValue2));
	r.skill                  = static_cast<uint32>(v.U(kTagTrapSkill));
	r.level                  = static_cast<uint32>(v.U(kTagTrapLevel));
	r.respawn_time           = static_cast<uint32>(v.U(kTagTrapRespawnTime));
	r.respawn_var            = static_cast<uint32>(v.U(kTagTrapRespawnVar));
	r.triggered_number       = static_cast<uint32>(v.U(kTagTrapTriggeredNumber));
	r.group                  = static_cast<uint32>(v.U(kTagTrapGroup));
	r.despawn_when_triggered = v.B(kTagTrapDespawnWhenTriggered);
	r.undetectable           = v.B(kTagTrapUndetectable);
	r.message                = std::string(v.Bytes(kTagTrapMessage));
	r.trigger_entity_id      = static_cast<uint16>(v.U(kTagTrapTriggerEntityId));
	r.trigger_uid            = v.Fixed64(kTagTrapTriggerUid);
	return DecodeTimer(v, kTagTrapRespawnTimer, timer_default::TrapRespawn(), r.respawn_timer, error) &&
		DecodeTimer(v, kTagTrapCheckAreaTimer, timer_default::TrapCheckArea(), r.check_area_timer, error) &&
		DecodeTimer(v, kTagTrapResetTimer, timer_default::TrapReset(), r.reset_timer, error) &&
		WireOk(v, "trap", error);
}

bool DecodeArea(const FieldView &v, AreaRecord &r, std::string &error)
{
	r = AreaRecord{};
	r.id    = static_cast<int32>(v.S(kTagAreaId));
	r.type  = static_cast<int32>(v.S(kTagAreaType));
	r.min_x = v.F(kTagAreaMinX);
	r.max_x = v.F(kTagAreaMaxX);
	r.min_y = v.F(kTagAreaMinY);
	r.max_y = v.F(kTagAreaMaxY);
	r.min_z = v.F(kTagAreaMinZ);
	r.max_z = v.F(kTagAreaMaxZ);
	return WireOk(v, "area", error);
}


bool DecodeProximity(const FieldView &v, ProximityRecord &r, std::string &error)
{
	r = ProximityRecord{};
	r.entity_id = static_cast<uint16>(v.U(kTagProximityEntityId));
	r.min_x     = v.F(kTagProximityMinX);
	r.max_x     = v.F(kTagProximityMaxX);
	r.min_y     = v.F(kTagProximityMinY);
	r.max_y     = v.F(kTagProximityMaxY);
	r.min_z     = v.F(kTagProximityMinZ);
	r.max_z     = v.F(kTagProximityMaxZ);
	r.say       = v.B(kTagProximitySay);
	r.set       = v.B(kTagProximitySet, true);
	return WireOk(v, "proximity", error);
}

bool DecodeNpc(const FieldView &v, NpcRecord &r, std::string &error)
{
	r = NpcRecord{};
	r.entity_id     = static_cast<uint16>(v.U(kTagNpcEntityId));
	r.npc_type_id   = static_cast<uint32>(v.U(kTagNpcNpcTypeId));
	r.spawn2_id     = static_cast<uint32>(v.U(kTagNpcSpawn2Id));
	r.spawngroup_id = static_cast<uint32>(v.U(kTagNpcSpawngroupId));
	r.name          = std::string(v.Bytes(kTagNpcName));
	if (v.Has(kTagNpcLastName)) {
		r.last_name = std::string(v.Bytes(kTagNpcLastName));
	}
	r.x       = v.F(kTagNpcX);
	r.y       = v.F(kTagNpcY);
	r.z       = v.F(kTagNpcZ);
	r.heading = v.F(kTagNpcHeading);
	if (v.Has(kTagNpcHp)) {
		r.hp = v.S(kTagNpcHp);
	}
	if (v.Has(kTagNpcMana)) {
		r.mana = v.S(kTagNpcMana);
	}
	auto opt_u32 = [&](uint32 tag, std::optional<uint32> &out) {
		if (v.Has(tag)) {
			out = static_cast<uint32>(v.U(tag));
		}
	};
	opt_u32(kTagNpcLevel, r.level);
	opt_u32(kTagNpcRace, r.race);
	opt_u32(kTagNpcGender, r.gender);
	opt_u32(kTagNpcTexture, r.texture);
	opt_u32(kTagNpcHelmTexture, r.helm_texture);
	if (v.Has(kTagNpcSize)) {
		r.size = v.F(kTagNpcSize);
	}
	r.appearance   = static_cast<uint32>(v.U(kTagNpcAppearance));
	r.invulnerable = v.B(kTagNpcInvulnerable);
	r.targetable   = v.B(kTagNpcTargetable, true);
	r.copper       = static_cast<uint32>(v.U(kTagNpcCopper));
	r.silver       = static_cast<uint32>(v.U(kTagNpcSilver));
	r.gold         = static_cast<uint32>(v.U(kTagNpcGold));
	r.platinum     = static_cast<uint32>(v.U(kTagNpcPlatinum));
	r.trap_trigger = v.B(kTagNpcTrapTrigger);
	r.rolled_level = static_cast<uint32>(v.U(kTagNpcRolledLevel));
	r.type_hash    = v.Fixed64(kTagNpcTypeHash);
	if (r.entity_id == 0 || r.npc_type_id == 0) {
		error = "an NPC record without its entity id or NPC type";
		return false;
	}

	std::vector<FieldView> list;
	if (!ParseNested(v, kTagNpcLootItems, kKindNpcLootItem, list, error)) {
		return false;
	}
	for (const auto &e : list) {
		NpcLootItemRecord i;
		i.item_id             = static_cast<uint32>(e.U(kTagNpcLootItemItemId));
		i.charges             = static_cast<uint16>(e.U(kTagNpcLootItemCharges));
		i.equip_slot          = static_cast<int16>(e.S(kTagNpcLootItemEquipSlot, -1));
		i.lootslot            = static_cast<uint16>(e.U(kTagNpcLootItemLootslot));
		i.aug[0]              = static_cast<uint32>(e.U(kTagNpcLootItemAug1));
		i.aug[1]              = static_cast<uint32>(e.U(kTagNpcLootItemAug2));
		i.aug[2]              = static_cast<uint32>(e.U(kTagNpcLootItemAug3));
		i.aug[3]              = static_cast<uint32>(e.U(kTagNpcLootItemAug4));
		i.aug[4]              = static_cast<uint32>(e.U(kTagNpcLootItemAug5));
		i.aug[5]              = static_cast<uint32>(e.U(kTagNpcLootItemAug6));
		i.attuned             = e.B(kTagNpcLootItemAttuned);
		i.custom_data         = std::string(e.Bytes(kTagNpcLootItemCustomData));
		i.ornament_icon       = static_cast<uint32>(e.U(kTagNpcLootItemOrnamentIcon));
		i.ornament_idfile     = static_cast<uint32>(e.U(kTagNpcLootItemOrnamentIdfile));
		i.ornament_hero_model = static_cast<uint32>(e.U(kTagNpcLootItemOrnamentHeroModel));
		i.trivial_min_level   = static_cast<uint16>(e.U(kTagNpcLootItemTrivialMinLevel));
		i.trivial_max_level   = static_cast<uint16>(e.U(kTagNpcLootItemTrivialMaxLevel));
		i.npc_min_level       = static_cast<uint16>(e.U(kTagNpcLootItemNpcMinLevel));
		i.npc_max_level       = static_cast<uint16>(e.U(kTagNpcLootItemNpcMaxLevel));
		i.lootdrop_id         = static_cast<uint32>(e.U(kTagNpcLootItemLootdropId));
		if (!WireOk(e, "loot item", error)) {
			return false;
		}
		r.loot_items.push_back(std::move(i));
	}

	if (!ParseNested(v, kTagNpcEntityVariables, kKindNpcEntityVariable, list, error)) {
		return false;
	}
	for (const auto &e : list) {
		r.entity_variables[std::string(e.Bytes(kTagNpcEntityVariableName))] =
			std::string(e.Bytes(kTagNpcEntityVariableValue));
		if (!WireOk(e, "entity variable", error)) {
			return false;
		}
	}

	if (!ParseNested(v, kTagNpcSpecialAbilities, kKindNpcSpecialAbility, list, error)) {
		return false;
	}
	int32 last = -1;
	for (const auto &e : list) {
		SpecialAbilityRecord a;
		a.ability = static_cast<int32>(e.U(kTagNpcSpecialAbilityAbility));
		a.level   = static_cast<int32>(e.S(kTagNpcSpecialAbilityLevel));
		if (!UnpackParams(e.Bytes(kTagNpcSpecialAbilityParams), a.params, error) ||
			!WireOk(e, "special ability", error)) {
			return false;
		}
		if (a.ability <= last || a.ability >= kSpecialAbilityMax) {
			error = "special abilities out of order or out of range";
			return false;
		}
		last = a.ability;
		r.special_abilities.push_back(a);
	}
	return WireOk(v, "npc", error);
}

} // namespace

bool DecodeNpcFields(std::string_view fields, NpcRecord &r, std::string &error, int depth)
{
	FieldView v;
	if (!v.Parse(fields, error, depth)) {
		return false;
	}
	return DecodeNpc(v, r, error);
}

bool ReadZoneLevel(const Blob &blob, ZoneLevelState &out, std::vector<std::string> &skipped, std::string &error)
{
	out = ZoneLevelState{};
	out.has_world_containers = false; // until an objects section at minor 2 or more says otherwise (slice WC)
	bool have_zone = false;
	bool have_ids  = false;
	for (const auto &section : blob.sections) {
		const uint16 id = section.id;
		if (id != kSectionZone && id != kSectionIds && id != kSectionSpawns && id != kSectionNpcs &&
			id != kSectionDoors && id != kSectionObjects && id != kSectionTraps) {
			continue;
		}
		if (id == kSectionObjects) {
			out.has_world_containers = section.minor >= kObjectsMinorWorldContainers;
		}
		for (const auto &rec : section.records) {
			if (rec.op == kOpUidSet) {
				continue;
			}
			if (rec.op != kOpUpsert) {
				error = "a full holds a remove in section " + SectionName(id);
				return false;
			}
			FieldView v;
			if (!v.Parse(rec.fields, error)) {
				error = SectionName(id) + " uid " + std::to_string(rec.uid) + ": " + error;
				return false;
			}
			bool ok = true;
			bool known = true;
			std::string e;
			switch (id) {
				case kSectionZone:
					if (rec.kind != kKindZone || rec.uid != 0) {
						known = false;
						break;
					}
					if (have_zone) {
						e = "a second zone record";
						ok = false;
						break;
					}
					have_zone = true;
					ok = DecodeZone(v, out.zone, e);
					break;
				case kSectionIds:
					if (rec.kind != kKindIds || rec.uid != 0) {
						known = false;
						break;
					}
					if (have_ids) {
						e = "a second ids record";
						ok = false;
						break;
					}
					have_ids = true;
					ok = DecodeIds(v, out.ids, e);
					break;
				case kSectionSpawns:
					if (rec.kind != kKindSpawn) {
						known = false;
						break;
					}
					ok = DecodeSpawn(rec.uid, v, out.spawns[rec.uid], e);
					break;
				case kSectionNpcs:
					if (rec.kind >= kKindPet && rec.kind <= kKindHealRotation) {
						continue; // S5-5's pets, swarm pets, bots, mercs and heal rotations: ReadCompanions
					}
					if (rec.kind != kKindNpc) {
						known = false;
						break;
					}
					ok = DecodeNpc(v, out.npcs[rec.uid], e);
					break;
				case kSectionDoors:
					if (rec.kind != kKindDoor) {
						known = false;
						break;
					}
					ok = DecodeDoor(v, out.doors[rec.uid], e);
					break;
				case kSectionObjects:
					if (rec.kind == kKindGroundSpawn) {
						ok = DecodeGroundSpawn(v, out.ground_spawns[rec.uid], e);
					} else if (rec.kind == kKindDroppedItem) {
						ok = DecodeDroppedItem(v, out.dropped_items[rec.uid], e);
					} else if (rec.kind == kKindWorldContainer) {
						ok = DecodeWorldContainer(rec.uid, v, out.world_containers[rec.uid], e);
					} else {
						known = false;
					}
					break;
				case kSectionTraps:
					if (rec.kind == kKindTrap) {
						ok = DecodeTrap(v, out.traps[rec.uid], e);
					} else if (rec.kind == kKindProximity) {
						ok = DecodeProximity(v, out.proximities[rec.uid], e);
					} else if (rec.kind == kKindArea) {
						ok = DecodeArea(v, out.areas[rec.uid], e);
						if (ok && rec.uid != AreaUid(out.areas[rec.uid].id)) {
							ok = false;
							e = "the area's uid does not match its id";
						}
					} else if (rec.kind == kKindBeacon || rec.kind == kKindAura || rec.kind == kKindEncounter) {
						// S5-6: read by ReadShortLived (corpse_records.h)
					} else {
						known = false;
					}
					break;
				default:
					break;
			}
			if (!known) {
				skipped.push_back(SectionName(id) + " uid " + std::to_string(rec.uid) + " kind " +
					std::to_string(rec.kind));
				continue;
			}
			if (!ok) {
				error = SectionName(id) + " uid " + std::to_string(rec.uid) + ": " + e;
				return false;
			}
		}
	}
	if (!have_zone || !have_ids) {
		error = !have_zone ? "the blob has no zone record" : "the blob has no ids record";
		return false;
	}
	return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Tools

std::string TagName(uint16 section, uint32 kind, uint32 tag)
{
	for (const auto &t : kTags) {
		if (t.section == section && t.kind == kind && t.tag == tag) {
			return t.name;
		}
	}
	for (const auto &t : kTags) {
		if (t.section == kAnySection && t.kind == kind && t.tag == tag) {
			return t.name;
		}
	}
	return "tag" + std::to_string(tag);
}

std::vector<SectionSize> SizeReport(const Blob &blob)
{
	std::vector<SectionSize> out;
	for (const auto &s : blob.sections) {
		SectionSize z;
		z.section = s.id;
		for (const auto &r : s.records) {
			// op, uid (upserts and removes), kind and length are counted as their varints and bytes roughly: the
			// fields are what the report is for.
			const uint64 bytes = r.fields.size();
			++z.records;
			z.bytes += bytes;
			auto &k = z.kinds[r.kind];
			++k.first;
			k.second += bytes;
			if (r.op == kOpUpsert) {
				z.digest += RecordHash(s.id, r.uid, r.kind, r.fields);
			}
		}
		out.push_back(std::move(z));
	}
	return out;
}

namespace {

std::string Printable(std::string_view b)
{
	std::string out = "\"";
	size_t n = 0;
	for (unsigned char c : b) {
		if (++n > 40) {
			out += "...";
			break;
		}
		if (c >= 0x20 && c < 0x7f && c != '"' && c != '\\') {
			out += static_cast<char>(c);
		} else {
			static const char *hex = "0123456789abcdef";
			out += "\\x";
			out += hex[c >> 4];
			out += hex[c & 15];
		}
	}
	return out + "\"";
}

std::string FieldText(const Field &f)
{
	switch (f.wire) {
		case kWireVarint: return std::to_string(f.value);
		case kWireSint: return std::to_string(UnZigZag(f.value));
		case kWireFixed32: {
			uint32 bits = static_cast<uint32>(f.value);
			float v;
			std::memcpy(&v, &bits, 4);
			return std::to_string(v);
		}
		case kWireFixed64: return std::to_string(f.value);
		case kWireBytes: return Printable(f.bytes);
		case kWireNested: return "[" + std::to_string(f.count) + " record(s)]";
	}
	return "?";
}

bool SameField(const Field &a, const Field &b)
{
	return a.wire == b.wire && a.value == b.value && a.bytes == b.bytes && a.count == b.count;
}

void DiffFields(
	uint16 section, uint32 kind, std::string_view a, std::string_view b, const std::string &where,
	std::vector<std::string> &lines, int depth)
{
	FieldView va;
	FieldView vb;
	std::string ea;
	std::string eb;
	if (!va.Parse(a, ea, depth) || !vb.Parse(b, eb, depth)) {
		lines.push_back(where + ": fields do not parse (" + (ea.empty() ? eb : ea) + ")");
		return;
	}
	std::set<uint32> tags;
	for (const auto &[t, f] : va.all()) {
		tags.insert(t);
	}
	for (const auto &[t, f] : vb.all()) {
		tags.insert(t);
	}
	for (uint32 t : tags) {
		const std::string name = TagName(section, kind, t);
		auto ia = va.all().find(t);
		auto ib = vb.all().find(t);
		if (ia == va.all().end()) {
			lines.push_back(where + " " + name + ": (default) -> " + FieldText(ib->second));
			continue;
		}
		if (ib == vb.all().end()) {
			lines.push_back(where + " " + name + ": " + FieldText(ia->second) + " -> (default)");
			continue;
		}
		if (SameField(ia->second, ib->second)) {
			continue;
		}
		if (ia->second.wire == kWireNested && ib->second.wire == kWireNested && depth < kMaxNesting) {
			std::vector<FieldView::NestedRecord> la;
			std::vector<FieldView::NestedRecord> lb;
			va.Nested(t, la);
			vb.Nested(t, lb);
			if (la.size() != lb.size()) {
				lines.push_back(where + " " + name + ": " + std::to_string(la.size()) + " -> " +
					std::to_string(lb.size()) + " record(s)");
			}
			const size_t n = std::min(la.size(), lb.size());
			for (size_t i = 0; i < n; ++i) {
				if (la[i].kind != lb[i].kind) {
					lines.push_back(where + " " + name + "[" + std::to_string(i) + "]: kind " +
						std::to_string(la[i].kind) + " -> " + std::to_string(lb[i].kind));
				} else if (la[i].fields != lb[i].fields) {
					DiffFields(section, la[i].kind, la[i].fields, lb[i].fields,
						where + " " + name + "[" + std::to_string(i) + "]", lines, depth + 1);
				}
			}
			continue;
		}
		lines.push_back(where + " " + name + ": " + FieldText(ia->second) + " -> " + FieldText(ib->second));
	}
}

} // namespace

namespace {

// " (kind <n>)", with the kind's name where the section has named kinds (section 21, S5-10).
std::string KindLabel(uint16 section, uint32 kind)
{
	if (section == kSectionSystems) {
		if (const SystemKindDef *k = FindSystemKind(kind)) {
			return " (kind " + std::to_string(kind) + " " + k->name + ")";
		}
	}
	return " (kind " + std::to_string(kind) + ")";
}

} // namespace

std::vector<std::string> DiffBlobs(const Blob &a, const Blob &b, size_t max_lines)
{
	std::vector<std::string> lines;
	using Records = std::map<uint64, const Record *>;
	std::map<uint16, std::pair<Records, Records>> sections;
	std::set<uint16> in_a;
	std::set<uint16> in_b;
	for (const auto &s : a.sections) {
		in_a.insert(s.id);
		for (const auto &r : s.records) {
			if (r.op == kOpUpsert) {
				sections[s.id].first[r.uid] = &r;
			}
		}
	}
	for (const auto &s : b.sections) {
		in_b.insert(s.id);
		for (const auto &r : s.records) {
			if (r.op == kOpUpsert) {
				sections[s.id].second[r.uid] = &r;
			}
		}
	}
	for (uint16 id : in_a) {
		if (!in_b.count(id)) {
			lines.push_back("section " + SectionName(id) + ": only in the first");
		}
	}
	for (uint16 id : in_b) {
		if (!in_a.count(id)) {
			lines.push_back("section " + SectionName(id) + ": only in the second");
		}
	}
	// Records only one side has (and kind changes) come before field changes: a capped diff keeps them, where a long
	// run of timer fields in an earlier section would push them past the cap.
	std::vector<std::string> field_lines;
	for (const auto &[id, pair] : sections) {
		const auto &[ra, rb] = pair;
		std::set<uint64> uids;
		for (const auto &[u, r] : ra) {
			uids.insert(u);
		}
		for (const auto &[u, r] : rb) {
			uids.insert(u);
		}
		for (uint64 u : uids) {
			const std::string where = SectionName(id) + "[" + std::to_string(u) + "]";
			auto ia = ra.find(u);
			auto ib = rb.find(u);
			if (ia == ra.end()) {
				lines.push_back(where + ": only in the second" + KindLabel(id, ib->second->kind));
			} else if (ib == rb.end()) {
				lines.push_back(where + ": only in the first" + KindLabel(id, ia->second->kind));
			} else if (ia->second->kind != ib->second->kind) {
				lines.push_back(where + ": kind " + std::to_string(ia->second->kind) + " -> " +
					std::to_string(ib->second->kind));
			} else if (ia->second->fields != ib->second->fields) {
				DiffFields(id, ia->second->kind, ia->second->fields, ib->second->fields, where, field_lines, 0);
			}
		}
	}
	lines.insert(lines.end(), field_lines.begin(), field_lines.end());
	if (lines.size() > max_lines) {
		const size_t more = lines.size() - max_lines;
		lines.resize(max_lines);
		lines.push_back("... and " + std::to_string(more) + " more difference(s)");
	}
	return lines;
}

} // namespace hs::zone_state
