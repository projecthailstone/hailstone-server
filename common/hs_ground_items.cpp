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
#include "common/hs_ground_items.h"
#include "common/hs_zone_owner.h"

#include "common/dbcore.h"
#include "common/item_instance.h"
#include "common/shareddb.h"
#include "common/zone_state/format.h"

#include "fmt/format.h"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <limits>

namespace hs::ground_items {

const char* const kCreateSql = R"(
CREATE TABLE IF NOT EXISTS `hs_ground_items` (
  `id` int unsigned NOT NULL AUTO_INCREMENT,
  `zone_id` int unsigned NOT NULL,
  `instance_id` int unsigned NOT NULL DEFAULT 0,
  `uid` bigint unsigned NOT NULL DEFAULT 0 COMMENT 'the object entity uid (zone-state.md 4); set again at each load',
  `x` double NOT NULL DEFAULT 0,
  `y` double NOT NULL DEFAULT 0,
  `z` double NOT NULL DEFAULT 0,
  `heading` double NOT NULL DEFAULT 0,
  `item_id` int unsigned NOT NULL DEFAULT 0 COMMENT 'the top item, for admins (item_data has it too)',
  `item_data` blob NOT NULL COMMENT 'hs::ground_items item format 1: the instance, charges, augments, bag contents',
  `dropped_by` int unsigned NOT NULL DEFAULT 0 COMMENT 'character id, 0 none',
  `dropped_at` datetime(3) NOT NULL COMMENT 'the DB server clock',
  `decay_at` datetime(3) NOT NULL COMMENT 'the DB server clock; a decayed row is deleted at the next load',
  PRIMARY KEY (`id`),
  KEY `zone_decay` (`zone_id`, `instance_id`, `decay_at`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
)";

namespace {

namespace zs = hs::zone_state;

enum ItemTag : uint32 {
	kTagItemId          = 1,
	kTagCharges         = 2,
	kTagColor           = 3,
	kTagAttuned         = 4,
	kTagCustomData      = 5,
	kTagOrnamentIcon    = 6,
	kTagOrnamentIdfile  = 7,
	kTagOrnamentHero    = 8,
	kTagAugment0        = 9, // 9-14: sockets 0-5
	kTagSerial          = 15,
	kTagSlot            = 16,
	kTagContents        = 17,
};
constexpr uint32 kKindContent = 1;

bool EncodeFields(const ItemData &item, int depth, zs::Fields &f)
{
	if (depth > kMaxItemDepth) {
		return false;
	}
	f.Varint(kTagItemId, item.item_id)
		.SintIf(kTagCharges, item.charges, 0)
		.VarintIf(kTagColor, item.color, 0)
		.BoolIf(kTagAttuned, item.attuned, false)
		.BytesIf(kTagCustomData, item.custom_data, {})
		.VarintIf(kTagOrnamentIcon, item.ornament_icon, 0)
		.VarintIf(kTagOrnamentIdfile, item.ornament_idfile, 0)
		.VarintIf(kTagOrnamentHero, item.ornament_hero_model, 0);
	for (uint32 i = 0; i < item.augments.size(); ++i) {
		f.VarintIf(kTagAugment0 + i, item.augments[i], 0);
	}
	f.SintIf(kTagSerial, item.serial, 0).VarintIf(kTagSlot, item.slot, 0);
	if (!item.contents.empty()) {
		zs::NestedList list;
		for (const auto &c : item.contents) {
			zs::Fields cf;
			if (!EncodeFields(c, depth + 1, cf)) {
				return false;
			}
			list.Add(kKindContent, cf);
		}
		if (!list.ok()) {
			return false;
		}
		f.Nested(kTagContents, list);
	}
	return f.ok();
}

bool DecodeFields(std::string_view fields, int depth, ItemData &out, std::string &error)
{
	if (depth > kMaxItemDepth) {
		error = "the item is nested too deep";
		return false;
	}
	zs::FieldView v;
	if (!v.Parse(fields, error)) {
		return false;
	}
	out                     = ItemData{};
	out.item_id             = static_cast<uint32>(v.U(kTagItemId));
	out.charges             = static_cast<int32>(v.S(kTagCharges));
	out.color               = static_cast<uint32>(v.U(kTagColor));
	out.attuned             = v.B(kTagAttuned);
	out.custom_data         = std::string(v.Bytes(kTagCustomData));
	out.ornament_icon       = static_cast<uint32>(v.U(kTagOrnamentIcon));
	out.ornament_idfile     = static_cast<uint32>(v.U(kTagOrnamentIdfile));
	out.ornament_hero_model = static_cast<uint32>(v.U(kTagOrnamentHero));
	for (uint32 i = 0; i < out.augments.size(); ++i) {
		out.augments[i] = static_cast<uint32>(v.U(kTagAugment0 + i));
	}
	out.serial = static_cast<int32>(v.S(kTagSerial));
	const uint64 slot = v.U(kTagSlot);
	if (slot > std::numeric_limits<uint8>::max()) {
		error = "a bag slot out of range";
		return false;
	}
	out.slot = static_cast<uint8>(slot);
	std::vector<zs::FieldView::NestedRecord> nested;
	if (!v.Nested(kTagContents, nested) || v.wire_error()) {
		error = "a field of the wrong type";
		return false;
	}
	if (out.item_id == 0) {
		error = "no item id";
		return false;
	}
	for (const auto &n : nested) {
		if (n.kind != kKindContent) {
			error = fmt::format("an unknown content kind {}", n.kind);
			return false;
		}
		ItemData c;
		if (!DecodeFields(n.fields, depth + 1, c, error)) {
			return false;
		}
		if (!out.contents.empty() && c.slot <= out.contents.back().slot) {
			error = "contents out of slot order";
			return false;
		}
		out.contents.push_back(std::move(c));
	}
	return true;
}

std::string Num(double v)
{
	// fmt's shortest form reads back to the same double; DOUBLE columns keep it.
	return fmt::format("{}", v);
}

const std::string kHex = "0123456789ABCDEF";

int HexDigit(char c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

template <typename T>
bool ParseNum(const char *s, T &out)
{
	if (!s) {
		return false;
	}
	const char *end = s + std::char_traits<char>::length(s);
	auto r = std::from_chars(s, end, out);
	return r.ec == std::errc() && r.ptr == end;
}

bool ParseDouble(const char *s, double &out)
{
	if (!s || !*s) {
		return false;
	}
	char *end = nullptr;
	out = std::strtod(s, &end);
	return end && *end == '\0';
}

} // namespace

std::string EncodeItem(const ItemData &item)
{
	zs::Fields f;
	if (!EncodeFields(item, 0, f)) {
		return {};
	}
	std::string out(1, static_cast<char>(kItemFormat));
	out += f.bytes();
	if (out.size() > kMaxItemBytes) {
		return {};
	}
	return out;
}

bool DecodeItem(std::string_view bytes, ItemData &out, std::string &error)
{
	if (bytes.empty()) {
		error = "empty item data";
		return false;
	}
	if (static_cast<uint8>(bytes[0]) != kItemFormat) {
		error = fmt::format("item data format {} (this build reads {})", static_cast<uint8>(bytes[0]), kItemFormat);
		return false;
	}
	return DecodeFields(bytes.substr(1), 0, out, error);
}

ItemData FromInstance(const EQ::ItemInstance &inst)
{
	ItemData d;
	d.item_id             = inst.GetID();
	d.charges             = inst.GetCharges();
	d.color               = inst.GetColor();
	d.attuned             = inst.IsAttuned();
	d.custom_data         = inst.GetCustomDataString();
	d.ornament_icon       = inst.GetOrnamentationIcon();
	d.ornament_idfile     = inst.GetOrnamentationIDFile();
	d.ornament_hero_model = inst.GetOrnamentHeroModel();
	const auto augments   = inst.GetAugmentIDs();
	for (size_t i = 0; i < d.augments.size() && i < augments.size(); ++i) {
		d.augments[i] = augments[i];
	}
	d.serial = inst.GetSerialNumber();
	for (int slot = 0; slot <= std::numeric_limits<uint8>::max(); ++slot) {
		const EQ::ItemInstance *c = inst.GetItem(static_cast<uint8>(slot));
		if (c && c->GetItem()) {
			ItemData cd = FromInstance(*c);
			cd.slot     = static_cast<uint8>(slot);
			d.contents.push_back(std::move(cd));
		}
	}
	return d;
}

EQ::ItemInstance *ToInstance(SharedDatabase &db, const ItemData &item, std::string &error)
{
	const EQ::ItemData *data = db.GetItem(item.item_id);
	if (!data) {
		error = fmt::format("item {} is not in the item table", item.item_id);
		return nullptr;
	}
	const int16 charges = static_cast<int16>(
		std::clamp<int32>(item.charges, std::numeric_limits<int16>::min(), std::numeric_limits<int16>::max()));
	EQ::ItemInstance *inst = db.CreateBaseItem(data, charges);
	if (!inst) {
		error = fmt::format("item {} could not be made", item.item_id);
		return nullptr;
	}
	inst->SetCharges(charges);
	if (!item.custom_data.empty()) {
		inst->SetCustomDataString(item.custom_data);
	}
	inst->SetOrnamentIcon(item.ornament_icon);
	inst->SetOrnamentationIDFile(item.ornament_idfile);
	inst->SetOrnamentHeroModel(item.ornament_hero_model);
	inst->SetAttuned(item.attuned);
	inst->SetColor(item.color);
	inst->SetSerialNumber(item.serial);
	if (data->IsClassCommon()) {
		for (uint8 i = 0; i < item.augments.size(); ++i) {
			if (item.augments[i]) {
				inst->PutAugment(&db, i, item.augments[i]);
			}
		}
	}
	for (const auto &c : item.contents) {
		std::string inner;
		EQ::ItemInstance *ci = ToInstance(db, c, inner);
		if (!ci) {
			error += (error.empty() ? "" : "; ") + fmt::format("bag slot {}: {}", c.slot, inner);
			continue;
		}
		inst->PutItem(c.slot, *ci);
		delete ci;
	}
	return inst;
}

std::string ToHex(std::string_view bytes)
{
	std::string out;
	out.reserve(bytes.size() * 2);
	for (unsigned char c : bytes) {
		out += kHex[c >> 4];
		out += kHex[c & 0xF];
	}
	return out;
}

bool FromHex(std::string_view hex, std::string &out)
{
	if (hex.size() % 2 != 0) {
		return false;
	}
	out.clear();
	out.reserve(hex.size() / 2);
	for (size_t i = 0; i < hex.size(); i += 2) {
		const int hi = HexDigit(hex[i]);
		const int lo = HexDigit(hex[i + 1]);
		if (hi < 0 || lo < 0) {
			return false;
		}
		out += static_cast<char>((hi << 4) | lo);
	}
	return true;
}

std::string InsertSql(const Drop &d)
{
	// An empty blob is written as '' (X'' is valid too, but '' reads plainer in a log).
	const std::string blob = d.item_data.empty() ? std::string("''") : "X'" + ToHex(d.item_data) + "'";
	return fmt::format(
		"INSERT INTO `hs_ground_items` (`zone_id`, `instance_id`, `uid`, `x`, `y`, `z`, `heading`, `item_id`, "
		"`item_data`, `dropped_by`, `dropped_at`, `decay_at`) VALUES ({}, {}, {}, {}, {}, {}, {}, {}, {}, {}, NOW(3), "
		"NOW(3) + INTERVAL {} MICROSECOND)",
		d.zone_id, d.instance_id, d.uid, Num(d.x), Num(d.y), Num(d.z), Num(d.heading), d.item_id, blob, d.dropped_by,
		static_cast<uint64>(d.decay_ms) * 1000);
}

std::string DeleteSql(uint32 id)
{
	return fmt::format("DELETE FROM `hs_ground_items` WHERE `id` = {}", id);
}

std::string SetUidSql(uint32 id, uint64 uid)
{
	return fmt::format("UPDATE `hs_ground_items` SET `uid` = {} WHERE `id` = {}", uid, id);
}

std::string LockSql(uint32 id)
{
	return fmt::format("SELECT `id` FROM `hs_ground_items` WHERE `id` = {} FOR UPDATE", id);
}

std::string LoadSql(uint32 zone_id, uint32 instance_id)
{
	// decay_ms: at least 1, so a row read in the last millisecond still makes an object with a running timer (a 0
	// period would never decay).
	return fmt::format(
		"SELECT `id`, `uid`, `x`, `y`, `z`, `heading`, `item_id`, HEX(`item_data`), `dropped_by`, "
		"GREATEST(1, TIMESTAMPDIFF(MICROSECOND, NOW(3), `decay_at`) DIV 1000) FROM `hs_ground_items` "
		"WHERE `zone_id` = {} AND `instance_id` = {} AND `decay_at` > NOW(3) ORDER BY `id`",
		zone_id, instance_id);
}

std::string PurgeSql(uint32 zone_id, uint32 instance_id)
{
	return fmt::format(
		"DELETE FROM `hs_ground_items` WHERE `zone_id` = {} AND `instance_id` = {} AND `decay_at` <= NOW(3)",
		zone_id, instance_id);
}

std::string ForgetInstancesSql(const std::vector<uint32> &instance_ids)
{
	std::string ids;
	for (uint32 id : instance_ids) {
		if (id == 0) {
			continue;
		}
		ids += (ids.empty() ? "" : ", ") + std::to_string(id);
	}
	if (ids.empty()) {
		return {};
	}
	return fmt::format("DELETE FROM `hs_ground_items` WHERE `instance_id` IN ({})", ids);
}

std::string SweepSql(uint32 limit)
{
	return fmt::format(
		"DELETE FROM `hs_ground_items` WHERE `decay_at` < NOW(3) - INTERVAL 1 DAY ORDER BY `id` LIMIT {}",
		std::max<uint32>(limit, 1));
}

bool ParseRow(const char *const *columns, size_t count, Row &out)
{
	if (count < 10) {
		return false;
	}
	Row r;
	uint64 decay = 0;
	if (!ParseNum(columns[0], r.id) || !ParseNum(columns[1], r.uid) || !ParseDouble(columns[2], r.x) ||
		!ParseDouble(columns[3], r.y) || !ParseDouble(columns[4], r.z) || !ParseDouble(columns[5], r.heading) ||
		!ParseNum(columns[6], r.item_id) || !columns[7] || !FromHex(columns[7], r.item_data) ||
		!ParseNum(columns[8], r.dropped_by) || !ParseNum(columns[9], decay)) {
		return false;
	}
	r.decay_ms = static_cast<uint32>(std::min<uint64>(std::max<uint64>(decay, 1), std::numeric_limits<uint32>::max()));
	out = std::move(r);
	return true;
}

uint32 DbInsert(DBcore &db, const Drop &d)
{
	hs::zone_owner::TouchZoneTables(); // S5-13: a zone-owned table (zone-state.md 9.2)
	if (d.item_data.empty()) {
		return 0;
	}
	auto r = db.QueryDatabase(InsertSql(d));
	return r.Success() ? r.LastInsertedID() : 0;
}

Taken DbLock(DBcore &db, uint32 id)
{
	hs::zone_owner::TouchZoneTables(); // S5-13: a zone-owned table (zone-state.md 9.2)
	auto r = db.QueryDatabase(LockSql(id));
	if (!r.Success()) {
		return Taken::Error;
	}
	return r.RowCount() > 0 ? Taken::Deleted : Taken::Gone;
}

Taken DbDelete(DBcore &db, uint32 id)
{
	hs::zone_owner::TouchZoneTables(); // S5-13: a zone-owned table (zone-state.md 9.2)
	auto r = db.QueryDatabase(DeleteSql(id));
	if (!r.Success()) {
		return Taken::Error;
	}
	return r.RowsAffected() > 0 ? Taken::Deleted : Taken::Gone;
}

bool DbSetUid(DBcore &db, uint32 id, uint64 uid)
{
	hs::zone_owner::TouchZoneTables(); // S5-13: a zone-owned table (zone-state.md 9.2)
	return db.QueryDatabase(SetUidSql(id, uid)).Success();
}

bool DbLoad(DBcore &db, uint32 zone_id, uint32 instance_id, std::vector<Row> &out, std::string &error)
{
	hs::zone_owner::TouchZoneTables(); // S5-13: a zone-owned table (zone-state.md 9.2)
	out.clear();
	auto purge = db.QueryDatabase(PurgeSql(zone_id, instance_id));
	if (!purge.Success()) {
		error = "purge: " + purge.ErrorMessage();
		return false;
	}
	auto r = db.QueryDatabase(LoadSql(zone_id, instance_id));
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
		Row parsed;
		if (!ParseRow(cols.data(), cols.size(), parsed)) {
			error += (error.empty() ? "" : "; ") + fmt::format("a malformed row (id {})", cols.empty() || !cols[0] ? "?" : cols[0]);
			continue;
		}
		out.push_back(std::move(parsed));
	}
	return true;
}

bool DbForgetInstances(DBcore &db, const std::vector<uint32> &instance_ids)
{
	const std::string sql = ForgetInstancesSql(instance_ids);
	return sql.empty() || db.QueryDatabase(sql).Success();
}

int64 DbSweep(DBcore &db, uint32 limit)
{
	auto r = db.QueryDatabase(SweepSql(limit));
	return r.Success() ? static_cast<int64>(r.RowsAffected()) : -1;
}

} // namespace hs::ground_items
