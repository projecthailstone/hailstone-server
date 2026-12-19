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
#include "common/hs_zone_effects.h"

#include "common/dbcore.h"
#include "common/hs_db_unit.h"
#include "common/hs_ground_items.h"
#include "common/zone_state/corpse_records.h"
#include "common/zone_state/format.h"
#include "common/zone_state/schema.h"

#include "fmt/format.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <map>
#include <set>

namespace hs::zone_effects {

const char* const kCreateSql = R"(
CREATE TABLE IF NOT EXISTS `hs_zone_effects` (
  `id` bigint unsigned NOT NULL AUTO_INCREMENT,
  `zone_id` int unsigned NOT NULL,
  `instance_id` int unsigned NOT NULL DEFAULT 0,
  `zone_seq` bigint unsigned NOT NULL COMMENT 'the zone state seq at the write (zone-state.md 5.1)',
  `kind` tinyint unsigned NOT NULL COMMENT '1 corpse_item_taken, 2 object_taken, 3 object_dropped, 4 npc_died, 5 merchant_stock, 6 grant, 7 container_changed',
  `entity_uid` bigint unsigned NOT NULL DEFAULT 0 COMMENT 'the entity it touched (zone-state.md 4); kind 6: the source',
  `slot` int unsigned NOT NULL DEFAULT 0 COMMENT 'per kind: equip slot, ground item id, spawn2 id, merchant id, event key, container parent id',
  `character_id` int unsigned NOT NULL DEFAULT 0,
  `item_id` int unsigned NOT NULL DEFAULT 0,
  `charges` int NOT NULL DEFAULT 0,
  `coin` bigint NOT NULL DEFAULT 0 COMMENT 'copper',
  `exp` bigint NOT NULL DEFAULT 0,
  `aa_exp` bigint NOT NULL DEFAULT 0,
  `data` blob NULL COMMENT 'kind 4: the corpse (uid, NPC type, loot, looters, look, place, timers: hs::zone_effects::EncodeDeath)',
  `created_at` datetime(3) NOT NULL DEFAULT current_timestamp(3),
  PRIMARY KEY (`id`),
  KEY `zone_seq` (`zone_id`, `instance_id`, `zone_seq`),
  KEY `created_at` (`created_at`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
)";

namespace {

using hs::zone_state::Fields;
using hs::zone_state::FieldView;
using hs::zone_state::NestedList;

constexpr uint32 kTagDeathCorpseUid = 1;
constexpr uint32 kTagDeathNpcType   = 2;
constexpr uint32 kTagDeathLoot      = 3;
constexpr uint32 kKindDeathLootItem = 1;
constexpr uint32 kTagDeathLooters     = 4;
constexpr uint32 kTagDeathPlaced      = 5;
constexpr uint32 kTagDeathName        = 6;
constexpr uint32 kTagDeathX           = 7;
constexpr uint32 kTagDeathY           = 8;
constexpr uint32 kTagDeathZ           = 9;
constexpr uint32 kTagDeathHeading     = 10;
constexpr uint32 kTagDeathRace        = 11;
constexpr uint32 kTagDeathGender      = 12;
constexpr uint32 kTagDeathClass       = 13;
constexpr uint32 kTagDeathDeity       = 14;
constexpr uint32 kTagDeathLevel       = 15;
constexpr uint32 kTagDeathTexture     = 16;
constexpr uint32 kTagDeathHelmTexture = 17;
constexpr uint32 kTagDeathSize        = 18;
constexpr uint32 kTagDeathUseModel    = 19;
constexpr uint32 kTagDeathDiedAtMs    = 20;
constexpr uint32 kTagDeathDecayMs     = 21;
constexpr uint32 kTagDeathUnlockMs    = 22;

template <typename T>
bool ParseNum(const char *s, T &out)
{
	if (!s || !*s) {
		return false;
	}
	const char *end = s + std::char_traits<char>::length(s);
	auto [p, ec] = std::from_chars(s, end, out);
	return ec == std::errc() && p == end;
}

} // namespace

const char* KindName(Kind kind)
{
	switch (kind) {
		case Kind::CorpseItemTaken:  return "corpse_item_taken";
		case Kind::ObjectTaken:      return "object_taken";
		case Kind::ObjectDropped:    return "object_dropped";
		case Kind::NpcDied:          return "npc_died";
		case Kind::MerchantStock:    return "merchant_stock";
		case Kind::Grant:            return "grant";
		case Kind::ContainerChanged: return "container_changed";
	}
	return "unknown";
}

bool ValidKind(uint32 kind)
{
	return kind >= kKindMin && kind <= kKindMax;
}

// ---- kind 4's data ---------------------------------------------------------------------------------------------------

std::string EncodeDeath(const DeathData &d)
{
	Fields f;
	f.VarintIf(kTagDeathCorpseUid, d.corpse_uid, 0).VarintIf(kTagDeathNpcType, d.npc_type_id, 0);
	if (!d.loot.empty()) {
		NestedList l;
		for (const auto &i : d.loot) {
			l.Add(kKindDeathLootItem, hs::zone_state::LootItemFields(i));
		}
		f.Nested(kTagDeathLoot, l);
	}
	f.BytesIf(kTagDeathLooters, hs::zone_state::PackLooters(d.looters), "");
	if (d.placed) {
		f.Bool(kTagDeathPlaced, true);
		f.BytesIf(kTagDeathName, d.name, "");
		f.Float(kTagDeathX, d.x).Float(kTagDeathY, d.y).Float(kTagDeathZ, d.z).Float(kTagDeathHeading, d.heading);
		f.VarintIf(kTagDeathRace, d.race, 0).VarintIf(kTagDeathGender, d.gender, 0)
			.VarintIf(kTagDeathClass, d.class_id, 0).VarintIf(kTagDeathDeity, d.deity, 0)
			.VarintIf(kTagDeathLevel, d.level, 0).VarintIf(kTagDeathTexture, d.texture, 0)
			.VarintIf(kTagDeathHelmTexture, d.helm_texture, 0);
		f.Float(kTagDeathSize, d.size);
		f.VarintIf(kTagDeathUseModel, d.use_model, 0);
	}
	f.VarintIf(kTagDeathDiedAtMs, d.died_at_ms, 0);
	f.VarintIf(kTagDeathDecayMs, d.decay_ms, 0).VarintIf(kTagDeathUnlockMs, d.unlock_ms, 0);
	std::string out(1, static_cast<char>(kDeathFormat));
	out += f.bytes();
	return out;
}

bool DecodeDeath(std::string_view bytes, DeathData &out, std::string &error)
{
	out = DeathData{};
	if (bytes.empty()) {
		error = "empty death data";
		return false;
	}
	if (static_cast<uint8>(bytes[0]) != kDeathFormat) {
		error = fmt::format("death data of unknown format {}", static_cast<uint8>(bytes[0]));
		return false;
	}
	FieldView v;
	if (!v.Parse(bytes.substr(1), error)) {
		return false;
	}
	DeathData d;
	d.corpse_uid  = v.U(kTagDeathCorpseUid);
	d.npc_type_id = static_cast<uint32>(v.U(kTagDeathNpcType));
	std::vector<FieldView::NestedRecord> list;
	if (v.Has(kTagDeathLoot) && !v.Nested(kTagDeathLoot, list)) {
		error = "death data: the loot is not a nested list";
		return false;
	}
	for (const auto &r : list) {
		if (r.kind != kKindDeathLootItem) {
			error = fmt::format("death data: a loot record of kind {}", r.kind);
			return false;
		}
		FieldView e;
		if (!e.Parse(r.fields, error, 1)) {
			return false;
		}
		d.loot.push_back(hs::zone_state::LootItemOf(e));
		if (e.wire_error()) {
			error = "death data: a loot field has the wrong wire type";
			return false;
		}
	}
	std::string looters_error;
	if (!hs::zone_state::UnpackLooters(v.Bytes(kTagDeathLooters), d.looters, looters_error)) {
		error = "death data: " + looters_error;
		return false;
	}
	d.placed = v.B(kTagDeathPlaced);
	if (d.placed) {
		d.name         = std::string(v.Bytes(kTagDeathName));
		d.x            = v.F(kTagDeathX);
		d.y            = v.F(kTagDeathY);
		d.z            = v.F(kTagDeathZ);
		d.heading      = v.F(kTagDeathHeading);
		d.race         = static_cast<uint32>(v.U(kTagDeathRace));
		d.gender       = static_cast<uint32>(v.U(kTagDeathGender));
		d.class_id     = static_cast<uint32>(v.U(kTagDeathClass));
		d.deity        = static_cast<uint32>(v.U(kTagDeathDeity));
		d.level        = static_cast<uint32>(v.U(kTagDeathLevel));
		d.texture      = static_cast<uint32>(v.U(kTagDeathTexture));
		d.helm_texture = static_cast<uint32>(v.U(kTagDeathHelmTexture));
		d.size         = v.F(kTagDeathSize);
		d.use_model    = static_cast<uint32>(v.U(kTagDeathUseModel));
	}
	d.died_at_ms = v.U(kTagDeathDiedAtMs);
	const uint64 decay  = v.U(kTagDeathDecayMs);
	const uint64 unlock = v.U(kTagDeathUnlockMs);
	if (decay > kTimerOff || unlock > kTimerOff) {
		error = "death data: a timer out of range";
		return false;
	}
	d.decay_ms  = static_cast<uint32>(decay);
	d.unlock_ms = static_cast<uint32>(unlock);
	if (v.wire_error()) {
		error = "death data: a field has the wrong wire type";
		return false;
	}
	out = std::move(d);
	return true;
}

CorpseTimes CorpseTimesAt(const DeathData &d, uint64 now_ms)
{
	CorpseTimes t;
	if (d.died_at_ms == 0) {
		return t;
	}
	t.known = true;
	const uint64 gone = now_ms > d.died_at_ms ? now_ms - d.died_at_ms : 0; // a clock behind the death's: none gone
	if (d.decay_ms == kTimerOff || d.decay_ms == 0) {
		t.decay_left_ms = kTimerOff;
	} else if (gone >= d.decay_ms) {
		t.decayed = true;
		return t;
	} else {
		t.decay_left_ms = static_cast<uint32>(d.decay_ms - gone);
	}
	if (d.unlock_ms == kTimerOff) {
		t.unlock_left_ms = kTimerOff;
		t.keep_looters   = true;
	} else if (gone >= d.unlock_ms) {
		t.unlock_left_ms = kTimerOff; // fired: open to all (Corpse::Process cleared the looters and disabled it)
		t.keep_looters   = false;
	} else {
		t.unlock_left_ms = static_cast<uint32>(d.unlock_ms - gone);
		t.keep_looters   = true;
	}
	return t;
}

// ---- reward credits --------------------------------------------------------------------------------------------------

uint32 EventKey(uint32 event_id, std::string_view name)
{
	const std::string s = fmt::format("{}:{}", event_id, name);
	uint32 h = 2166136261u;
	for (unsigned char c : s) {
		h ^= c;
		h *= 16777619u;
	}
	return h;
}

Effect GrantEffect(const Grant &g)
{
	Effect e;
	e.kind         = Kind::Grant;
	e.entity_uid   = g.source_uid;
	e.slot         = g.event_key;
	e.character_id = g.character_id;
	e.item_id      = g.item_id;
	e.charges      = g.charges;
	e.coin         = g.coin;
	e.exp          = g.exp;
	e.aa_exp       = g.aa_exp;
	return e;
}

Grant GrantOf(const Effect &e)
{
	Grant g;
	g.source_uid   = e.entity_uid;
	g.event_key    = e.slot;
	g.character_id = e.character_id;
	g.item_id      = e.item_id;
	g.charges      = e.charges;
	g.coin         = e.coin;
	g.exp          = e.exp;
	g.aa_exp       = e.aa_exp;
	return g;
}

size_t CreditBook::Arm(const std::vector<Effect> &rows, uint64 now_ms, uint64 lifetime_ms)
{
	size_t n = 0;
	for (const auto &r : rows) {
		if (r.kind != Kind::Grant) {
			continue;
		}
		credits_.push_back(Credit{GrantOf(r), now_ms + lifetime_ms});
		++n;
	}
	return n;
}

bool CreditBook::Take(const Grant &g, uint64 now_ms)
{
	Expire(now_ms);
	for (auto it = credits_.begin(); it != credits_.end(); ++it) {
		if (it->grant == g) {
			credits_.erase(it);
			return true;
		}
	}
	return false;
}

size_t CreditBook::Expire(uint64 now_ms)
{
	const size_t before = credits_.size();
	credits_.erase(std::remove_if(credits_.begin(), credits_.end(),
		[now_ms](const Credit &c) { return c.expires_ms <= now_ms; }), credits_.end());
	return before - credits_.size();
}

GrantContext::Source GrantContext::EnterSource(uint64 source_uid, uint32 event_id, std::string_view name)
{
	const Source previous = source_;
	source_.on  = true;
	source_.uid = source_uid;
	source_.key = EventKey(event_id, name);
	return previous;
}

GrantContext::Decision GrantContext::Decide(Grant &g, uint64 now_ms)
{
	if (!source_.on || packet_depth_ > 0) {
		return Decision::NotAGrant;
	}
	g.source_uid = source_.uid;
	g.event_key  = source_.key;
	if (!credits_.empty() && credits_.Take(g, now_ms)) {
		return Decision::Skip;
	}
	return Decision::Write;
}

// ---- the restore plan ------------------------------------------------------------------------------------------------

RestorePlan PlanRestore(std::vector<Effect> rows, uint64 snapshot_seq)
{
	RestorePlan plan;
	std::stable_sort(rows.begin(), rows.end(), [](const Effect &a, const Effect &b) { return a.id < b.id; });

	// The deaths first, so the kind 1 rows of their corpses (which come after the death, in id order) fold into them.
	std::map<uint64, size_t> death_by_corpse; // corpse uid -> step index
	std::map<uint32, size_t> last_merchant;   // merchant id -> row index of its last kind 5 row
	std::map<uint32, size_t> last_container;  // parent id -> row index of its last kind 7 row
	std::vector<bool>        live(rows.size(), false);

	for (size_t i = 0; i < rows.size(); ++i) {
		const Effect &r = rows[i];
		if (r.zone_seq <= snapshot_seq) {
			continue;
		}
		plan.max_seq = std::max(plan.max_seq, r.zone_seq);
		if (!ValidKind(static_cast<uint32>(r.kind))) {
			plan.notes.push_back(fmt::format("effect {} of unknown kind {} skipped", r.id, static_cast<uint32>(r.kind)));
			continue;
		}
		live[i] = true;
		if (r.kind == Kind::MerchantStock) {
			last_merchant[r.slot] = i;
		} else if (r.kind == Kind::ContainerChanged) {
			last_container[r.slot] = i;
		}
	}

	for (size_t i = 0; i < rows.size(); ++i) {
		if (!live[i]) {
			continue;
		}
		const Effect &r = rows[i];
		switch (r.kind) {
			case Kind::NpcDied: {
				Step s;
				s.kind = r.kind;
				s.row  = r;
				std::string error;
				if (!r.data.empty() && !DecodeDeath(r.data, s.death, error)) {
					plan.notes.push_back(fmt::format("effect {} (npc_died, NPC uid {}): {}; the NPC stays dead with no "
						"corpse", r.id, r.entity_uid, error));
					s.death = DeathData{};
				}
				s.corpse_coin = r.coin;
				if (s.death.corpse_uid) {
					death_by_corpse[s.death.corpse_uid] = plan.steps.size();
				}
				plan.steps.push_back(std::move(s));
				break;
			}
			case Kind::CorpseItemTaken: {
				auto d = death_by_corpse.find(r.entity_uid);
				if (d == death_by_corpse.end()) {
					plan.steps.push_back(Step{r.kind, r, {}, 0});
					break;
				}
				Step &death = plan.steps[d->second];
				if (r.item_id == 0) {
					death.corpse_coin = std::max<int64>(0, death.corpse_coin - r.coin);
					break;
				}
				auto &loot = death.death.loot;
				auto  it   = std::find_if(loot.begin(), loot.end(), [&r](const hs::zone_state::NpcLootItemRecord &l) {
					return l.item_id == r.item_id && static_cast<uint16>(l.equip_slot) == static_cast<uint16>(r.slot);
				});
				if (it == loot.end()) {
					it = std::find_if(loot.begin(), loot.end(), [&r](const hs::zone_state::NpcLootItemRecord &l) {
						return l.item_id == r.item_id;
					});
				}
				if (it == loot.end()) {
					plan.notes.push_back(fmt::format("effect {} (corpse_item_taken, item {}) finds no such item in the "
						"recorded loot of corpse uid {}", r.id, r.item_id, r.entity_uid));
				} else {
					loot.erase(it);
				}
				break;
			}
			case Kind::MerchantStock:
				if (last_merchant[r.slot] == i) {
					plan.steps.push_back(Step{r.kind, r, {}, 0});
				}
				break;
			case Kind::ContainerChanged:
				if (last_container[r.slot] == i) {
					plan.steps.push_back(Step{r.kind, r, {}, 0});
				}
				break;
			case Kind::Grant:
				plan.credits.push_back(r);
				break;
			case Kind::ObjectTaken:
			case Kind::ObjectDropped:
				plan.steps.push_back(Step{r.kind, r, {}, 0});
				break;
		}
	}
	return plan;
}

// ---- rows and SQL ----------------------------------------------------------------------------------------------------

std::string InsertSql(const Effect &e)
{
	const std::string blob = e.data.empty() ? std::string("NULL") : "X'" + hs::ground_items::ToHex(e.data) + "'";
	return fmt::format(
		"INSERT INTO `hs_zone_effects` (`zone_id`, `instance_id`, `zone_seq`, `kind`, `entity_uid`, `slot`, "
		"`character_id`, `item_id`, `charges`, `coin`, `exp`, `aa_exp`, `data`) VALUES ({}, {}, {}, {}, {}, {}, {}, {}, "
		"{}, {}, {}, {}, {})",
		e.zone_id, e.instance_id, e.zone_seq, static_cast<uint32>(e.kind), e.entity_uid, e.slot, e.character_id,
		e.item_id, e.charges, e.coin, e.exp, e.aa_exp, blob);
}

std::string LoadSql(uint32 zone_id, uint32 instance_id, uint64 above_seq)
{
	return fmt::format(
		"SELECT `id`, `zone_seq`, `kind`, `entity_uid`, `slot`, `character_id`, `item_id`, `charges`, `coin`, `exp`, "
		"`aa_exp`, HEX(COALESCE(`data`, '')) FROM `hs_zone_effects` WHERE `zone_id` = {} AND `instance_id` = {} AND "
		"`zone_seq` > {} ORDER BY `id`",
		zone_id, instance_id, above_seq);
}

std::string MaxSeqSql(uint32 zone_id, uint32 instance_id)
{
	return fmt::format(
		"SELECT COALESCE(MAX(`zone_seq`), 0) FROM `hs_zone_effects` WHERE `zone_id` = {} AND `instance_id` = {}",
		zone_id, instance_id);
}

std::string PruneSql(uint32 zone_id, uint32 instance_id, uint64 below_seq, uint32 limit)
{
	return fmt::format(
		"DELETE FROM `hs_zone_effects` WHERE `zone_id` = {} AND `instance_id` = {} AND `zone_seq` < {} LIMIT {}",
		zone_id, instance_id, below_seq, limit);
}

std::string SweepSql(uint32 keep_minutes, uint32 limit)
{
	return fmt::format(
		"DELETE FROM `hs_zone_effects` WHERE `created_at` < NOW(3) - INTERVAL {} MINUTE LIMIT {}", keep_minutes, limit);
}

uint32 SweepKeepMinutes(uint32 crash_window_minutes)
{
	return crash_window_minutes + kOldestFullMinutes + kSweepMarginMinutes;
}

bool ParseRow(const char *const *columns, size_t count, Effect &out)
{
	if (count < 12) {
		return false;
	}
	Effect e;
	uint32 kind = 0;
	if (!ParseNum(columns[0], e.id) || !ParseNum(columns[1], e.zone_seq) || !ParseNum(columns[2], kind) ||
		!ParseNum(columns[3], e.entity_uid) || !ParseNum(columns[4], e.slot) || !ParseNum(columns[5], e.character_id) ||
		!ParseNum(columns[6], e.item_id) || !ParseNum(columns[7], e.charges) || !ParseNum(columns[8], e.coin) ||
		!ParseNum(columns[9], e.exp) || !ParseNum(columns[10], e.aa_exp) || !columns[11] ||
		!hs::ground_items::FromHex(columns[11], e.data) || kind > 255) {
		return false;
	}
	e.kind = static_cast<Kind>(kind);
	out    = std::move(e);
	return true;
}

// ---- the DB calls ----------------------------------------------------------------------------------------------------

bool DbWrite(DBcore &db, const Effect &e)
{
	hs::db::AddZoneParticipant(e.zone_id, e.instance_id);
	return db.QueryDatabase(InsertSql(e)).Success();
}

bool DbLoad(DBcore &db, uint32 zone_id, uint32 instance_id, uint64 above_seq, std::vector<Effect> &out,
	std::string &error)
{
	out.clear();
	auto r = db.QueryDatabase(LoadSql(zone_id, instance_id, above_seq));
	if (!r.Success()) {
		error = "load: " + r.ErrorMessage();
		return false;
	}
	std::vector<const char *> cols;
	for (auto row : r) {
		cols.clear();
		for (uint32 i = 0; i < r.ColumnCount(); ++i) {
			cols.push_back(row[i]);
		}
		Effect e;
		if (!ParseRow(cols.data(), cols.size(), e)) {
			error += (error.empty() ? "" : "; ") +
				fmt::format("a malformed row (id {})", cols.empty() || !cols[0] ? "?" : cols[0]);
			continue;
		}
		e.zone_id     = zone_id;
		e.instance_id = instance_id;
		out.push_back(std::move(e));
	}
	return true;
}

bool DbMaxSeq(DBcore &db, uint32 zone_id, uint32 instance_id, uint64 &out)
{
	out = 0;
	auto r = db.QueryDatabase(MaxSeqSql(zone_id, instance_id));
	if (!r.Success()) {
		return false;
	}
	for (auto row : r) {
		return ParseNum(row[0], out);
	}
	return true;
}

int64 DbPrune(DBcore &db, uint32 zone_id, uint32 instance_id, uint64 below_seq, uint32 limit)
{
	auto r = db.QueryDatabase(PruneSql(zone_id, instance_id, below_seq, limit));
	return r.Success() ? static_cast<int64>(r.RowsAffected()) : -1;
}

int64 SweepBatches(const std::function<int64()> &batch, uint32 limit, uint32 max_batches, uint64 budget_ms,
	const std::function<uint64()> &elapsed_ms)
{
	int64 total = 0;
	for (uint32 i = 0; i < std::max<uint32>(1, max_batches); ++i) {
		const int64 n = batch();
		if (n < 0) {
			return total > 0 ? total : -1;
		}
		total += n;
		if (limit == 0 || static_cast<uint64>(n) < limit || elapsed_ms() >= budget_ms) {
			break;
		}
	}
	return total;
}

int64 DbSweep(DBcore &db, uint32 keep_minutes, uint32 limit, uint32 max_batches, uint64 budget_ms)
{
	const std::string sql   = SweepSql(keep_minutes, limit);
	const auto        start = std::chrono::steady_clock::now();
	return SweepBatches(
		[&] {
			auto r = db.QueryDatabase(sql);
			return r.Success() ? static_cast<int64>(r.RowsAffected()) : int64{-1};
		},
		limit, max_batches, budget_ms,
		[&] {
			return static_cast<uint64>(std::chrono::duration_cast<std::chrono::milliseconds>(
				std::chrono::steady_clock::now() - start).count());
		});
}

} // namespace hs::zone_effects
