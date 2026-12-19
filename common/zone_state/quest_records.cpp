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
#include "common/zone_state/quest_records.h"

#include "common/zone_state/zone_records.h"

#include <set>

namespace hs::zone_state {

namespace {

void PutTimer(Fields &f, uint32 tag, const QuestTimerState &t)
{
	NestedList l;
	l.Add(kKindTimer, EncodeTimer(t, QuestTimerState{}));
	f.Nested(tag, l);
}

// A timer field that must be there (a quest timer is nothing without its timer).
bool GetTimer(const FieldView &v, uint32 tag, QuestTimerState &out, const char *what, std::string &error)
{
	if (!v.Has(tag)) {
		error = std::string("a ") + what + " has no timer";
		return false;
	}
	return DecodeTimer(v, tag, QuestTimerState{}, out, error);
}

bool ParseList(const FieldView &v, uint32 tag, uint32 kind, std::vector<FieldView> &out, std::string &error)
{
	out.clear();
	std::vector<FieldView::NestedRecord> raw;
	if (!v.Nested(tag, raw)) {
		error = "tag " + std::to_string(tag) + " is not a nested list";
		return false;
	}
	for (const auto &r : raw) {
		if (r.kind != kind) {
			error = "tag " + std::to_string(tag) + " holds a record of kind " + std::to_string(r.kind) + ", not " +
				std::to_string(kind);
			return false;
		}
		FieldView e;
		if (!e.Parse(r.fields, error, 1)) {
			return false;
		}
		out.push_back(std::move(e));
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

bool DecodeOwner(const FieldView &v, QuestOwnerRecord &r, std::string &error)
{
	r = QuestOwnerRecord{};
	r.entity_id    = static_cast<uint16>(v.U(kTagQuestOwnerEntityId));
	r.character_id = static_cast<uint32>(v.U(kTagQuestOwnerCharacterId));
	r.encounter    = std::string(v.Bytes(kTagQuestOwnerEncounter));
	if (!WireOk(v, "quest owner", error)) {
		return false;
	}
	std::vector<FieldView> list;
	if (!ParseList(v, kTagQuestOwnerTimers, kKindQuestTimer, list, error)) {
		return false;
	}
	for (const auto &e : list) {
		QuestTimerRecord t;
		t.name = std::string(e.Bytes(kTagQuestTimerName));
		if (!GetTimer(e, kTagQuestTimerTimer, t.timer, "quest timer", error) || !WireOk(e, "quest timer", error)) {
			return false;
		}
		r.timers.push_back(std::move(t));
	}
	if (!ParseList(v, kTagQuestOwnerPaused, kKindQuestPaused, list, error)) {
		return false;
	}
	for (const auto &e : list) {
		QuestPausedRecord p;
		p.name         = std::string(e.Bytes(kTagQuestPausedName));
		p.remaining_ms = static_cast<uint32>(e.U(kTagQuestPausedRemainingMs));
		if (!WireOk(e, "paused quest timer", error)) {
			return false;
		}
		r.paused.push_back(std::move(p));
	}
	return true;
}

bool DecodeSignals(const FieldView &v, std::vector<QuestSignalRecord> &out, std::string &error)
{
	out.clear();
	std::vector<FieldView> list;
	if (!ParseList(v, kTagQuestSignalsSignals, kKindQuestSignal, list, error)) {
		return false;
	}
	for (const auto &e : list) {
		QuestSignalRecord s;
		s.npc_id    = static_cast<int32>(e.S(kTagQuestSignalNpcId));
		s.signal_id = static_cast<int32>(e.S(kTagQuestSignalSignalId));
		if (!GetTimer(e, kTagQuestSignalTimer, s.timer, "signal timer", error) || !WireOk(e, "signal timer", error)) {
			return false;
		}
		out.push_back(s);
	}
	return true;
}

} // namespace

Fields EncodeQuestOwner(const QuestOwnerRecord &r)
{
	Fields f;
	f.VarintIf(kTagQuestOwnerEntityId, r.entity_id, 0)
		.VarintIf(kTagQuestOwnerCharacterId, r.character_id, 0)
		.BytesIf(kTagQuestOwnerEncounter, r.encounter, "");
	if (!r.timers.empty()) {
		NestedList l;
		for (const auto &t : r.timers) {
			Fields e;
			e.Bytes(kTagQuestTimerName, t.name);
			PutTimer(e, kTagQuestTimerTimer, t.timer);
			l.Add(kKindQuestTimer, e);
		}
		f.Nested(kTagQuestOwnerTimers, l);
	}
	if (!r.paused.empty()) {
		NestedList l;
		for (const auto &p : r.paused) {
			Fields e;
			e.Bytes(kTagQuestPausedName, p.name).VarintIf(kTagQuestPausedRemainingMs, p.remaining_ms, 0);
			l.Add(kKindQuestPaused, e);
		}
		f.Nested(kTagQuestOwnerPaused, l);
	}
	return f;
}

Fields EncodeQuestSignals(const std::vector<QuestSignalRecord> &signals)
{
	Fields f;
	NestedList l;
	for (const auto &s : signals) {
		Fields e;
		e.SintIf(kTagQuestSignalNpcId, s.npc_id, 0).SintIf(kTagQuestSignalSignalId, s.signal_id, 0);
		PutTimer(e, kTagQuestSignalTimer, s.timer);
		l.Add(kKindQuestSignal, e);
	}
	f.Nested(kTagQuestSignalsSignals, l);
	return f;
}

void AddQuest(StateBuilder &b, const QuestState &s)
{
	for (const auto &[uid, r] : s.owners) {
		if (r.timers.empty() && r.paused.empty()) {
			continue;
		}
		b.Add(kSectionQuest, uid, kKindQuestOwner, EncodeQuestOwner(r));
	}
	if (!s.signals.empty()) {
		b.Add(kSectionQuest, kQuestSignalsUid, kKindQuestSignals, EncodeQuestSignals(s.signals));
	}
}

bool ReadQuest(const Blob &blob, QuestState &out, std::vector<std::string> &skipped, std::string &error)
{
	out = QuestState{};
	bool have_signals = false;
	for (const auto &section : blob.sections) {
		if (section.id != kSectionQuest) {
			continue;
		}
		for (const auto &rec : section.records) {
			if (rec.op == kOpUidSet) {
				continue;
			}
			if (rec.op != kOpUpsert) {
				error = "a full holds a remove in section quest";
				return false;
			}
			const std::string where = "quest uid " + std::to_string(rec.uid) + " kind " + std::to_string(rec.kind);
			FieldView v;
			std::string e;
			switch (rec.kind) {
				case kKindQuestOwner: {
					if (rec.uid & kContentUidBit) {
						error = where + ": an owner's uid is not an entity uid";
						return false;
					}
					QuestOwnerRecord r;
					if (!v.Parse(rec.fields, e) || !DecodeOwner(v, r, e)) {
						error = where + ": " + e;
						return false;
					}
					out.owners[rec.uid] = std::move(r);
					break;
				}
				case kKindQuestSignals:
					if (rec.uid != kQuestSignalsUid || have_signals) {
						error = where + ": the signal record is not at its uid, or is there twice";
						return false;
					}
					if (!v.Parse(rec.fields, e) || !DecodeSignals(v, out.signals, e)) {
						error = where + ": " + e;
						return false;
					}
					have_signals = true;
					break;
				default:
					skipped.push_back(where + " (a kind this build does not know)");
					break;
			}
		}
	}
	return true;
}

QuestOwnerPlan PlanQuestOwners(const std::vector<QuestOwnerLive> &live, const std::map<uint64, QuestOwnerRecord> &records)
{
	QuestOwnerPlan plan;
	std::map<uint64, QuestOwnerPlan::Pair> paired; // by record uid
	std::set<size_t> taken;

	auto pass = [&](QuestOwnerBy by) {
		for (const auto &[uid, r] : records) {
			if (paired.count(uid)) {
				continue;
			}
			if (by == QuestOwnerBy::kCharacter && r.character_id == 0) {
				continue;
			}
			if (by == QuestOwnerBy::kEncounter && r.encounter.empty()) {
				continue;
			}
			for (size_t i = 0; i < live.size(); ++i) {
				if (taken.count(i)) {
					continue;
				}
				const auto &l = live[i];
				const bool match = by == QuestOwnerBy::kUid ? l.uid == uid
					: by == QuestOwnerBy::kCharacter ? l.character_id == r.character_id
					: l.encounter == r.encounter;
				if (match) {
					paired[uid] = {uid, i, by};
					taken.insert(i);
					break;
				}
			}
		}
	};
	pass(QuestOwnerBy::kUid);
	pass(QuestOwnerBy::kCharacter);
	pass(QuestOwnerBy::kEncounter);

	for (const auto &[uid, r] : records) {
		auto it = paired.find(uid);
		if (it == paired.end()) {
			plan.dropped.push_back(uid);
		} else {
			plan.pairs.push_back(it->second);
		}
	}
	for (size_t i = 0; i < live.size(); ++i) {
		if (taken.count(i) || !live[i].has_timers) {
			continue;
		}
		(live[i].keep_unnamed ? plan.kept : plan.cleared).push_back(i);
	}
	return plan;
}

QuestListsPlan PlanQuestLists(std::vector<QuestOwnerLive> owners, const std::vector<uint64> &running_mob_uid,
	const std::vector<uint64> &paused_key, const std::map<uint64, QuestOwnerRecord> &records)
{
	QuestListsPlan out;
	std::set<uint64> here;
	for (const auto &o : owners) {
		here.insert(o.uid);
	}

	// 1 and 2: re-key the running timers, drop those without a mob and the paused ones no live owner holds.
	out.running_key = running_mob_uid;
	out.keep_paused.assign(paused_key.size(), 0);
	std::set<uint64> with_timers;
	for (uint64 k : out.running_key) {
		if (k) {
			with_timers.insert(k);
		}
	}
	for (size_t i = 0; i < paused_key.size(); ++i) {
		if (here.count(paused_key[i])) {
			out.keep_paused[i] = 1;
			with_timers.insert(paused_key[i]);
		}
	}

	// 3: pair.
	for (auto &o : owners) {
		o.has_timers = with_timers.count(o.uid) != 0;
	}
	out.owners = PlanQuestOwners(owners, records);

	// 4: what a paired or cleared owner holds now goes.
	std::set<uint64> replaced;
	for (const auto &p : out.owners.pairs) {
		replaced.insert(owners[p.live].uid);
	}
	for (size_t i : out.owners.cleared) {
		replaced.insert(owners[i].uid);
	}
	for (auto &k : out.running_key) {
		if (replaced.count(k)) {
			k = 0;
		}
	}
	for (size_t i = 0; i < paused_key.size(); ++i) {
		if (out.keep_paused[i] && replaced.count(paused_key[i])) {
			out.keep_paused[i] = 0;
		}
	}
	return out;
}

} // namespace hs::zone_state
