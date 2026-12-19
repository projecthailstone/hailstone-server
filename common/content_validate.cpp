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
#include "common/content_validate.h"

#include "common/content_aa.h"

#include "common/database.h"

#include "common/emu_constants.h"
#include "common/patches/rof2.h"
#include "common/repositories/damageshieldtypes_repository.h"
#include "common/repositories/spells_new_repository.h"
#include "common/spdat.h"
#include "common/strings.h"

#include "fmt/format.h"

#include <algorithm>
#include <cstdlib>
#include <unordered_map>

namespace hs::content {

namespace {

// The range of the record field a column is built into (its own type, signedness included). Strict rows must fit
// it; legacy rows only warn past the field's width (LegacyRange), so a same-width sign change that stock rows rely on
// (-1 in a uint32, 255 in an int8) costs no warning. A trailing `true` marks a documented -1 sentinel ("none") that
// strict rows may also hold.
#define HS_U8  INT64_C(0), INT64_C(255)
#define HS_U16 INT64_C(0), INT64_C(65535)
#define HS_S16 INT64_C(-32768), INT64_C(32767)
#define HS_U32 INT64_C(0), INT64_C(4294967295)
#define HS_S32 INT64_C(-2147483648), INT64_C(2147483647)

// One entry per column BuildItem reads, in the order it reads them. Kinds follow BuildItem: a Clamp is kClamped, a
// "!= 0" or a bool field kBool, an Items:Disable* rule kRule (checked as what the column is without the rule), a
// strn0cpy kString (the field less its terminator), a parsed text column kParsed; everything else kExact at the
// type of the field it goes into (the narrowest, for bardtype). ItemColumnsTest holds the list to BuildItem.
const std::vector<ItemColumn> kItemColumns = {
	{"id", ColumnKind::kExact, ColumnKind::kExact, HS_U32},
	{"minstatus", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"Name", ColumnKind::kString, ColumnKind::kString, 0, 63},
	{"lore", ColumnKind::kString, ColumnKind::kString, 0, 79},
	{"comment", ColumnKind::kString, ColumnKind::kString, 0, 254},
	{"artifactflag", ColumnKind::kBool, ColumnKind::kBool, 0, 0},
	{"attuneable", ColumnKind::kRule, ColumnKind::kBool, 0, 0},
	{"benefitflag", ColumnKind::kBool, ColumnKind::kBool, 0, 0},
	{"fvnodrop", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"placeable", ColumnKind::kBool, ColumnKind::kBool, 0, 0},
	{"magic", ColumnKind::kBool, ColumnKind::kBool, 0, 0},
	{"nodrop", ColumnKind::kRule, ColumnKind::kExact, HS_U8},
	{"nopet", ColumnKind::kRule, ColumnKind::kBool, 0, 0},
	{"norent", ColumnKind::kRule, ColumnKind::kExact, HS_U8},
	{"notransfer", ColumnKind::kRule, ColumnKind::kBool, 0, 0},
	{"pendingloreflag", ColumnKind::kBool, ColumnKind::kBool, 0, 0},
	{"questitemflag", ColumnKind::kBool, ColumnKind::kBool, 0, 0},
	{"stackable", ColumnKind::kBool, ColumnKind::kBool, 0, 0},
	{"tradeskills", ColumnKind::kBool, ColumnKind::kBool, 0, 0},
	{"summonedflag", ColumnKind::kBool, ColumnKind::kBool, 0, 0},
	{"loregroup", ColumnKind::kRule, ColumnKind::kExact, HS_S32},
	{"augtype", ColumnKind::kExact, ColumnKind::kExact, HS_U32},
	{"itemtype", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"subtype", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"expendablearrow", ColumnKind::kExact, ColumnKind::kExact, HS_U16},
	{"light", ColumnKind::kClamped, ColumnKind::kClamped, -128, 127},
	{"maxcharges", ColumnKind::kExact, ColumnKind::kExact, HS_S16},
	{"size", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"stacksize", ColumnKind::kExact, ColumnKind::kExact, HS_S16},
	{"weight", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"potionbelt", ColumnKind::kRule, ColumnKind::kBool, 0, 0},
	{"potionbeltslots", ColumnKind::kRule, ColumnKind::kExact, HS_U8},
	{"favor", ColumnKind::kExact, ColumnKind::kExact, HS_U32},
	{"guildfavor", ColumnKind::kExact, ColumnKind::kExact, HS_U32},
	{"price", ColumnKind::kExact, ColumnKind::kExact, HS_U32},
	{"sellrate", ColumnKind::kReal, ColumnKind::kReal, 0, 0},
	{"color", ColumnKind::kExact, ColumnKind::kExact, HS_U32},
	{"elitematerial", ColumnKind::kExact, ColumnKind::kExact, HS_U32},
	{"herosforgemodel", ColumnKind::kExact, ColumnKind::kExact, HS_U32, true},
	{"icon", ColumnKind::kExact, ColumnKind::kExact, HS_U32},
	{"idfile", ColumnKind::kString, ColumnKind::kString, 0, 29},
	{"material", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"cr", ColumnKind::kClamped, ColumnKind::kClamped, -128, 127},
	{"dr", ColumnKind::kClamped, ColumnKind::kClamped, -128, 127},
	{"fr", ColumnKind::kClamped, ColumnKind::kClamped, -128, 127},
	{"mr", ColumnKind::kClamped, ColumnKind::kClamped, -128, 127},
	{"pr", ColumnKind::kClamped, ColumnKind::kClamped, -128, 127},
	{"svcorruption", ColumnKind::kClamped, ColumnKind::kClamped, -128, 127},
	{"heroic_cr", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"heroic_dr", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"heroic_fr", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"heroic_mr", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"heroic_pr", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"heroic_svcorrup", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"aagi", ColumnKind::kClamped, ColumnKind::kClamped, -128, 127},
	{"acha", ColumnKind::kClamped, ColumnKind::kClamped, -128, 127},
	{"adex", ColumnKind::kClamped, ColumnKind::kClamped, -128, 127},
	{"aint", ColumnKind::kClamped, ColumnKind::kClamped, -128, 127},
	{"asta", ColumnKind::kClamped, ColumnKind::kClamped, -128, 127},
	{"astr", ColumnKind::kClamped, ColumnKind::kClamped, -128, 127},
	{"awis", ColumnKind::kClamped, ColumnKind::kClamped, -128, 127},
	{"heroic_agi", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"heroic_cha", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"heroic_dex", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"heroic_int", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"heroic_sta", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"heroic_str", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"heroic_wis", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"hp", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"regen", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"mana", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"manaregen", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"endur", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"enduranceregen", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"banedmgamt", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"banedmgbody", ColumnKind::kExact, ColumnKind::kExact, HS_U32},
	{"banedmgrace", ColumnKind::kExact, ColumnKind::kExact, HS_U32},
	{"banedmgraceamt", ColumnKind::kExact, ColumnKind::kExact, HS_U32},
	{"elemdmgtype", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"elemdmgamt", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"backstabdmg", ColumnKind::kExact, ColumnKind::kExact, HS_U32},
	{"damage", ColumnKind::kExact, ColumnKind::kExact, HS_U32},
	{"delay", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"range", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"ac", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"accuracy", ColumnKind::kClamped, ColumnKind::kClamped, -128, 127},
	{"attack", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"avoidance", ColumnKind::kClamped, ColumnKind::kClamped, -128, 127},
	{"clairvoyance", ColumnKind::kExact, ColumnKind::kExact, HS_U32},
	{"combateffects", ColumnKind::kParsed, ColumnKind::kParsed, -128, 127},
	{"damageshield", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"dotshielding", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"dsmitigation", ColumnKind::kExact, ColumnKind::kExact, HS_U32},
	{"haste", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"healamt", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"purity", ColumnKind::kExact, ColumnKind::kExact, HS_U32},
	{"powersourcecapacity", ColumnKind::kExact, ColumnKind::kExact, HS_U32},
	{"shielding", ColumnKind::kClamped, ColumnKind::kClamped, -128, 127},
	{"spelldmg", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"spellshield", ColumnKind::kClamped, ColumnKind::kClamped, -128, 127},
	{"strikethrough", ColumnKind::kClamped, ColumnKind::kClamped, -128, 127},
	{"stunresist", ColumnKind::kClamped, ColumnKind::kClamped, -128, 127},
	{"augrestrict", ColumnKind::kExact, ColumnKind::kExact, HS_U32},
	{"classes", ColumnKind::kExact, ColumnKind::kExact, HS_U32},
	{"deity", ColumnKind::kExact, ColumnKind::kExact, HS_U32},
	{"itemclass", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"races", ColumnKind::kExact, ColumnKind::kExact, HS_U32},
	{"reclevel", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"recskill", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"reqlevel", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"slots", ColumnKind::kExact, ColumnKind::kExact, HS_U32},
	{"skillmodvalue", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"skillmodmax", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"skillmodtype", ColumnKind::kExact, ColumnKind::kExact, HS_U32, true},
	{"extradmgskill", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"extradmgamt", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"bardtype", ColumnKind::kRule, ColumnKind::kExact, HS_U8},
	{"bardvalue", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"factionamt1", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"factionmod1", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"factionamt2", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"factionmod2", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"factionamt3", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"factionmod3", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"factionamt4", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"factionmod4", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"augdistiller", ColumnKind::kExact, ColumnKind::kExact, HS_U32},
	{"augslot1type", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"augslot1visible", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"augslot2type", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"augslot2visible", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"augslot3type", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"augslot3visible", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"augslot4type", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"augslot4visible", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"augslot5type", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"augslot5visible", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"augslot6type", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"augslot6visible", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"ldontheme", ColumnKind::kExact, ColumnKind::kExact, HS_U32},
	{"ldonprice", ColumnKind::kExact, ColumnKind::kExact, HS_U32},
	{"ldonsellbackrate", ColumnKind::kExact, ColumnKind::kExact, HS_U32},
	{"ldonsold", ColumnKind::kExact, ColumnKind::kExact, HS_U32},
	{"pointtype", ColumnKind::kExact, ColumnKind::kExact, HS_U32},
	{"bagsize", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"bagslots", ColumnKind::kClamped, ColumnKind::kClamped, 0, static_cast<int64>(EQ::invbag::SLOT_COUNT)},
	{"bagtype", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"bagwr", ColumnKind::kClamped, ColumnKind::kClamped, 0, 100},
	{"bardeffect", ColumnKind::kRule, ColumnKind::kExact, HS_S32},
	{"bardlevel", ColumnKind::kRule, ColumnKind::kExact, HS_U8},
	{"bardlevel2", ColumnKind::kRule, ColumnKind::kExact, HS_U8},
	{"book", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"booktype", ColumnKind::kExact, ColumnKind::kExact, HS_U32, true},
	{"casttime", ColumnKind::kExact, ColumnKind::kExact, HS_U32},
	{"casttime_", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"clickeffect", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"clicktype", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"clicklevel", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"clicklevel2", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"clickname", ColumnKind::kString, ColumnKind::kString, 0, 64},
	{"recastdelay", ColumnKind::kExact, ColumnKind::kExact, HS_U32},
	{"recasttype", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"focuseffect", ColumnKind::kRule, ColumnKind::kExact, HS_S32},
	{"focustype", ColumnKind::kRule, ColumnKind::kExact, HS_U8},
	{"focuslevel", ColumnKind::kRule, ColumnKind::kExact, HS_U8},
	{"focuslevel2", ColumnKind::kRule, ColumnKind::kExact, HS_U8},
	{"focusname", ColumnKind::kRule, ColumnKind::kString, 0, 64},
	{"proceffect", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"proctype", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"proclevel", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"proclevel2", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"procname", ColumnKind::kString, ColumnKind::kString, 0, 64},
	{"procrate", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"scrolleffect", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"scrolltype", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"scrolllevel", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"scrolllevel2", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"scrollname", ColumnKind::kString, ColumnKind::kString, 0, 64},
	{"worneffect", ColumnKind::kExact, ColumnKind::kExact, HS_S32},
	{"worntype", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"wornlevel", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"wornlevel2", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"wornname", ColumnKind::kString, ColumnKind::kString, 0, 64},
	{"evoid", ColumnKind::kExact, ColumnKind::kExact, HS_U32},
	{"evoitem", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"evolvinglevel", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"evomax", ColumnKind::kExact, ColumnKind::kExact, HS_U8},
	{"charmfileid", ColumnKind::kParsed, ColumnKind::kParsed, HS_U32, true},
	{"charmfile", ColumnKind::kString, ColumnKind::kString, 0, 31},
	{"filename", ColumnKind::kString, ColumnKind::kString, 0, 32},
	{"scriptfileid", ColumnKind::kExact, ColumnKind::kExact, HS_U32},
};

#undef HS_U8
#undef HS_U16
#undef HS_S16
#undef HS_U32
#undef HS_S32

// The kinds' accessors, in kItemColumns' order (null for a column the repository lacks: never, a unit test checks).
const std::vector<const ItemColumnAccess*>& KindAccessors()
{
	static const std::vector<const ItemColumnAccess*> access = [] {
		std::vector<const ItemColumnAccess*> v;
		for (const auto& c : kItemColumns) {
			v.push_back(FindItemColumn(c.name));
		}
		return v;
	}();
	return access;
}

std::string HashExpr(const std::vector<std::string>& columns)
{
	std::vector<std::string> parts;
	for (const auto& c : columns) {
		const auto name = c.size() > 1 && c.front() == '`' ? c : fmt::format("`{}`", c);
		parts.push_back(fmt::format("IFNULL(CAST({} AS CHAR), 0x00)", name));
	}
	return fmt::format("CONV(LEFT(MD5(CONCAT_WS(0x1f, {})), 16), 16, 10)", Strings::Implode(", ", parts));
}

std::string HashSql(const std::string& key, const std::vector<std::string>& columns, const std::string& table)
{
	return fmt::format("SELECT `{}`, {} FROM `{}`", key, HashExpr(columns), table);
}

bool ParseInt(std::string_view text, int64& out)
{
	while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
		text.remove_prefix(1);
	}
	while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) {
		text.remove_suffix(1);
	}
	if (text.empty() || text.size() > 19) {
		return false;
	}
	const size_t sign = text.front() == '-' || text.front() == '+' ? 1 : 0;
	if (sign == text.size()) {
		return false;
	}
	for (size_t j = sign; j < text.size(); ++j) {
		if (text[j] < '0' || text[j] > '9') {
			return false;
		}
	}
	out = std::strtoll(std::string(text).c_str(), nullptr, 10);
	return true;
}

// Whether a value held in a field of field_bits survives a member of wire_bits: read signed or unsigned, it fits the
// member's width (signed or unsigned). Widening, and a same-width sign change, never lose anything.
bool Survives(int64 value, int field_bits, int wire_bits)
{
	if (field_bits <= 0 || wire_bits <= 0 || wire_bits >= field_bits || field_bits > 63) {
		return true;
	}
	const uint64 mask  = (uint64(1) << field_bits) - 1;
	const uint64 unsig = static_cast<uint64>(value) & mask;
	const int64  sign  = (unsig >> (field_bits - 1)) ? static_cast<int64>(unsig) - static_cast<int64>(mask) - 1
	                                                 : static_cast<int64>(unsig);
	const int64  low   = -(int64(1) << (wire_bits - 1));
	const int64  high  = (int64(1) << wire_bits) - 1;
	return (sign >= low && sign <= high) || unsig <= static_cast<uint64>(high);
}

std::vector<std::string_view> SplitFields(std::string_view line)
{
	std::vector<std::string_view> f;
	size_t                        start = 0;
	for (;;) {
		const auto at = line.find('^', start);
		f.push_back(line.substr(start, at == std::string_view::npos ? std::string_view::npos : at - start));
		if (at == std::string_view::npos) {
			return f;
		}
		start = at + 1;
	}
}

int64 FieldInt(const std::vector<std::string_view>& f, int i)
{
	int64 v = 0;
	if (i >= 0 && static_cast<size_t>(i) < f.size()) {
		ParseInt(f[i], v);
	}
	return v;
}

size_t Errors(const Findings& out)
{
	return static_cast<size_t>(std::count_if(out.begin(), out.end(), [](const Finding& f) { return f.error; }));
}

} // namespace

// ---- Row classes -----------------------------------------------------------------------------------------------

const char* RowClassName(RowClass c)
{
	switch (c) {
	case RowClass::kAdded: return "added";
	case RowClass::kChanged: return "changed";
	case RowClass::kBaseline: return "baseline";
	case RowClass::kUnchanged: return "unchanged";
	}
	return "unknown";
}

bool DomainJournaled(const State& journal, uint8 domain)
{
	if (journal.set_id == 0 || journal.version == 0) {
		return false;
	}
	const auto it = journal.rows.lower_bound(RowKey{domain, std::string()});
	return it != journal.rows.end() && it->first.first == domain;
}

RowClass ClassOf(const State& journal, bool journaled, const RowKey& key, const Stored& next_row)
{
	if (!journaled) {
		return RowClass::kBaseline;
	}
	const auto old = journal.rows.find(key);
	if (old == journal.rows.end() || old->second.deleted) {
		return RowClass::kAdded;
	}
	return old->second.hash == next_row.hash && !old->second.resend ? RowClass::kUnchanged : RowClass::kChanged;
}

// ---- Findings --------------------------------------------------------------------------------------------------

std::string Finding::Text() const
{
	return column.empty() ? fmt::format("{} {}: {}", DomainName(domain), key, reason)
	                      : fmt::format("{} {} {}: {}", DomainName(domain), key, column, reason);
}

void Add(Findings& out, bool strict, uint8 domain, std::string key, std::string column, std::string reason)
{
	Finding f;
	f.domain = domain;
	f.key    = std::move(key);
	f.column = std::move(column);
	f.reason = std::move(reason);
	f.error  = strict;
	out.push_back(std::move(f));
}

std::string ReportText(const std::vector<std::string>& lines, size_t limit)
{
	std::string out;
	for (size_t i = 0; i < lines.size() && i < limit; ++i) {
		if (i) {
			out += "; ";
		}
		out += lines[i];
	}
	if (lines.size() > limit) {
		out += fmt::format("; and {} more (in world's log)", lines.size() - limit);
	}
	return out;
}

// ---- Item columns ----------------------------------------------------------------------------------------------

const ItemColumnAccess* FindItemColumn(std::string_view name)
{
	static const std::unordered_map<std::string, const ItemColumnAccess*> by_name = [] {
		std::unordered_map<std::string, const ItemColumnAccess*> m;
		for (const auto& c : ItemColumnAccessors()) {
			m.emplace(c.name, &c);
		}
		return m;
	}();
	const auto it = by_name.find(std::string(name));
	return it == by_name.end() ? nullptr : it->second;
}

std::pair<int64, int64> LegacyRange(const ItemColumn& c)
{
	if (c.checked_as != ColumnKind::kExact) {
		return {c.min, c.max};
	}
	if (c.min < 0) { // a signed field: its unsigned reading too
		return {c.min, -c.min * 2 - 1};
	}
	return {-((c.max + 1) / 2), c.max}; // an unsigned field: its signed reading too
}

const char* ColumnKindName(ColumnKind k)
{
	switch (k) {
	case ColumnKind::kExact: return "exact";
	case ColumnKind::kBool: return "bool";
	case ColumnKind::kRule: return "rule";
	case ColumnKind::kClamped: return "clamped";
	case ColumnKind::kParsed: return "parsed";
	case ColumnKind::kString: return "string";
	case ColumnKind::kReal: return "real";
	}
	return "unknown";
}

const std::vector<ItemColumn>& ItemColumnKinds()
{
	return kItemColumns;
}

std::vector<std::string> ItemBuiltColumns()
{
	std::vector<std::string> names;
	for (const auto& c : kItemColumns) {
		names.emplace_back(c.name);
	}
	return names;
}

std::string ItemHashSql()
{
	return HashSql("id", ItemBuiltColumns(), "items");
}

std::string DamageShieldHashSql()
{
	return HashSql("spellid", DamageshieldtypesRepository::Columns(), "damageshieldtypes");
}

std::string ItemHashExpr()
{
	return HashExpr(ItemBuiltColumns());
}

std::string DamageShieldHashExpr()
{
	return HashExpr(DamageshieldtypesRepository::Columns());
}

uint64 SqlHash(const char* value)
{
	return value ? std::strtoull(value, nullptr, 10) : 0;
}

// Declared in content_build.h (ReadBootSource reads with it); here beside the SQL it runs.
bool ReadServerHashes(Database& db, Rows& rows, std::string& error)
{
	const size_t had  = rows.size();
	const auto   read = [&](const std::string& sql, uint8 domain, const char* table) {
		auto r = db.QueryDatabase(sql, false);
		if (!r.Success()) {
			error = fmt::format("{} could not be hashed: {}", table, r.ErrorMessage());
			return false;
		}
		rows.reserve(rows.size() + r.RowCount());
		for (auto row = r.begin(); row != r.end(); ++row) {
			rows.push_back(HashedRow(domain, row[0] ? row[0] : "", SqlHash(row[1])));
		}
		return true;
	};
	// domains 18-21 since slice R5 (content_aa.cpp)
	if (read(ItemHashSql(), kDomainItems, "items") &&
		read(DamageShieldHashSql(), kDomainSpellServer, "damageshieldtypes") && ReadAaHashes(db, rows, error)) {
		return true;
	}
	rows.resize(had);
	return false;
}

std::shared_ptr<const State> ServerBaseline(const Rows& rows)
{
	auto state = std::make_shared<State>();
	for (const auto& row : rows) {
		Stored st;
		st.hash = row.hash;
		state->rows.emplace(RowKey{row.domain, row.key}, std::move(st));
	}
	return state;
}

std::unordered_set<uint32> LiveSpellIds(const State& next)
{
	std::unordered_set<uint32> ids;
	const auto                 first = next.rows.lower_bound(RowKey{kDomainSpells, std::string()});
	for (auto it = first; it != next.rows.end() && it->first.first == kDomainSpells; ++it) {
		if (!it->second.deleted) {
			ids.insert(Strings::ToUnsignedInt(it->first.second));
		}
	}
	return ids;
}

// ---- Items -----------------------------------------------------------------------------------------------------

void CheckItemColumns(const ItemsRepository::Items& row, bool strict, Findings& out)
{
	const auto key = std::to_string(row.id);
	if (row.id < 1 || static_cast<int64>(row.id) > static_cast<int64>(kMaxItemId)) {
		Add(out, strict, kDomainItems, key, "id", fmt::format("an item id is 1 to {} (the link format)", kMaxItemId));
	}

	const auto& access = KindAccessors();
	for (size_t i = 0; i < kItemColumns.size(); ++i) {
		const auto& c = kItemColumns[i];
		const auto* a = access[i];
		if (!a) {
			continue;
		}
		switch (c.checked_as) {
		case ColumnKind::kExact:
		case ColumnKind::kClamped: {
			if (!a->number) {
				break;
			}
			const auto v = a->number(row);
			if (c.checked_as == ColumnKind::kClamped) {
				if (v < c.min || v > c.max) {
					Add(
						out, strict, kDomainItems, key, c.name,
						fmt::format("{} is outside {} to {} (clamped when it only warns)", v, c.min, c.max)
					);
				}
				break;
			}
			const auto [low, high] = strict ? std::pair<int64, int64>{c.min, c.max} : LegacyRange(c);
			if ((v < low || v > high) && !(strict && c.minus_one && v == -1)) {
				Add(
					out, strict, kDomainItems, key, c.name,
					fmt::format(
						"{} does not fit the record's field ({} to {}{})", v, c.min, c.max, c.minus_one ? ", or -1" : ""
					)
				);
			}
			break;
		}
		case ColumnKind::kParsed: {
			// as BuildItem reads it (Strings::IsNumber): empty, or digits with a leading '-'; anything else builds as 0
			const auto text = a->text(row);
			if (text.empty()) {
				break;
			}
			int64 v = 0;
			if (text.find_first_of(" \t+") != std::string::npos || !ParseInt(text, v)) {
				Add(out, strict, kDomainItems, key, c.name, fmt::format("'{}' is not a number (it builds as 0)", text));
			}
			else if ((v < c.min || v > c.max) && !(c.minus_one && v == -1)) {
				Add(out, strict, kDomainItems, key, c.name, fmt::format("{} is outside {} to {}", v, c.min, c.max));
			}
			break;
		}
		case ColumnKind::kString: {
			const auto text = a->text(row);
			if (static_cast<int64>(text.size()) > c.max) {
				Add(
					out, strict, kDomainItems, key, c.name,
					fmt::format("{} bytes, the field holds {} (cut when it only warns)", text.size(), c.max)
				);
			}
			if (std::string_view(c.name) == "Name" && text.empty()) {
				Add(out, strict, kDomainItems, key, c.name, "an item needs a name");
			}
			break;
		}
		default:
			break; // kBool, kReal: any value
		}
	}
}

void CheckItemWire(const EQ::ItemData& record, uint32 id, bool strict, Findings& out)
{
	for (const auto& l : RoF2::ItemWireLimits()) {
		if (!l.get) {
			continue;
		}
		for (int n = 0; n < l.count; ++n) {
			const int64 v = l.get(record, n);
			if (!Survives(v, l.field_bits, l.wire_bits)) {
				Add(
					out, strict, kDomainItems, std::to_string(id),
					l.count > 1 ? fmt::format("{}[{}]", l.field, n) : std::string(l.field),
					fmt::format("{} does not fit the client's {}-bit field", v, l.wire_bits)
				);
			}
		}
	}
}

bool CheckItem(const ItemsRepository::Items& row, RowClass cls, const ItemCheckContext& ctx, Findings& out)
{
	const bool   strict = Strict(cls);
	const size_t before = Errors(out);
	const auto   key    = std::to_string(row.id);

	CheckItemColumns(row, strict, out);

	EQ::ItemData         record{};
	std::vector<Problem> problems;
	BuildItem(row, ctx.rules, Strictness::kLegacy, record, problems);
	CheckItemWire(record, static_cast<uint32>(row.id), strict, out);

	// effects: 0, -1, or a spell of the next state that is not retired
	const std::pair<const char*, int32> effects[] = {
		{"clickeffect", row.clickeffect}, {"proceffect", row.proceffect},     {"worneffect", row.worneffect},
		{"focuseffect", row.focuseffect}, {"scrolleffect", row.scrolleffect}, {"bardeffect", row.bardeffect},
	};
	for (const auto& [column, spell] : effects) {
		if (spell == 0 || spell == -1) {
			continue;
		}
		if (spell < 0 || !ctx.next.spells.count(static_cast<uint32>(spell))) {
			Add(out, strict, kDomainItems, key, column, fmt::format("spell {} does not exist (or is retired)", spell));
		}
	}

	// a container that was applied stays one, with at least its slots: what is in them stays reachable
	if (cls == RowClass::kChanged && ctx.served) {
		EQ::ItemData served{};
		if (ctx.served(static_cast<uint32>(row.id), served) && served.ItemClass == EQ::item::ItemClassBag) {
			if (record.ItemClass != served.ItemClass) {
				Add(out, true, kDomainItems, key, "itemclass", "an applied container cannot stop being one (make a new item)");
			}
			else if (record.BagSlots < served.BagSlots) {
				Add(
					out, true, kDomainItems, key, "bagslots",
					fmt::format(
						"an applied container cannot lose slots ({} to {}; make a new item)", served.BagSlots, record.BagSlots
					)
				);
			}
		}
	}

	return Errors(out) == before;
}

// ---- Spells ----------------------------------------------------------------------------------------------------

const std::vector<SpellIdEffect>& SpellIdEffects()
{
	using S = EffectSlot;
	static const std::vector<SpellIdEffect> effects = {
		{SpellEffect::WeaponProc, S::kBase, false},
		{SpellEffect::LimitSpell, S::kBase, true},
		{SpellEffect::RangedProc, S::kBase, false},
		{SpellEffect::SkillAttackProc, S::kMax, false},
		{SpellEffect::CastOnFadeEffect, S::kBase, false},
		{SpellEffect::DefensiveProc, S::kBase, false},
		{SpellEffect::CastOnRuneFadeEffect, S::kBase, false},
		{SpellEffect::TriggerOnCast, S::kLimit, false},
		{SpellEffect::SpellTrigger, S::kLimit, false},
		{SpellEffect::ProcOnKillShot, S::kLimit, false},
		{SpellEffect::ProcOnSpellKillShot, S::kLimit, false},
		{SpellEffect::CastOnFadeEffectAlways, S::kBase, false},
		{SpellEffect::ApplyEffect, S::kLimit, false},
		{SpellEffect::SympatheticProc, S::kLimit, false},
		{SpellEffect::CastOnCurer, S::kBase, false},
		{SpellEffect::CastOnCure, S::kBase, false},
		{SpellEffect::CastonNumHitFade, S::kBase, false},
		{SpellEffect::CastonFocusEffect, S::kBase, false},
		{SpellEffect::AddMeleeProc, S::kBase, false},
		{SpellEffect::TriggerOnReqTarget, S::kBase, false},
		{SpellEffect::TriggerOnReqCaster, S::kBase, false},
		{SpellEffect::Weapon_Stance, S::kBase, false},
		{SpellEffect::Fc_Cast_Spell_On_Land, S::kLimit, false},
	};
	return effects;
}

int64 EffectSpellId(int effect, int64 base, int64 limit, int64 max)
{
	for (const auto& e : SpellIdEffects()) {
		if (e.effect != effect) {
			continue;
		}
		const int64 v = e.slot == EffectSlot::kBase ? base : e.slot == EffectSlot::kLimit ? limit : max;
		return e.absolute && v < 0 ? -v : v;
	}
	return 0;
}

const SpellFields& SpellFieldIndex()
{
	static const SpellFields fields = [] {
		SpellFields f{};
		const auto  columns = SpellsNewRepository::Columns();
		const auto  index   = [&](const std::string& name) {
			for (size_t i = 0; i < columns.size(); ++i) {
				if (Strings::ToLower(columns[i]) == Strings::ToLower(name)) {
					return static_cast<int>(i);
				}
			}
			return -1;
		};
		for (int i = 0; i < 12; ++i) {
			f.effectid[i] = index(fmt::format("effectid{}", i + 1));
			f.base[i]     = index(fmt::format("effect_base_value{}", i + 1));
			f.limit[i]    = index(fmt::format("effect_limit_value{}", i + 1));
			f.max[i]      = index(fmt::format("max{}", i + 1));
		}
		for (int i = 0; i < 4; ++i) {
			f.components[i] = index(fmt::format("components{}", i + 1));
			f.noexpend[i]   = index(fmt::format("NoexpendReagent{}", i + 1));
		}
		f.recourse = index("RecourseLink");
		return f;
	}();
	return fields;
}

bool CheckSpell(uint32 id, std::string_view payload, RowClass cls, const NextIds& next, Findings& out)
{
	const bool   strict = Strict(cls);
	const size_t before = Errors(out);
	const auto   key    = std::to_string(id);
	const auto&  idx    = SpellFieldIndex();
	const auto   f      = SplitFields(payload);

	for (int i = 0; i < 12; ++i) {
		const int64 effect = FieldInt(f, idx.effectid[i]);
		if (effect != kBlankSpellEffect && (effect < 0 || effect > kHighestSpellEffect)) {
			Add(
				out, strict, kDomainSpells, key, fmt::format("effectid{}", i + 1),
				fmt::format("effect {} is not one the server knows", effect)
			);
			continue;
		}
		const int64 named = EffectSpellId(
			static_cast<int>(effect), FieldInt(f, idx.base[i]), FieldInt(f, idx.limit[i]), FieldInt(f, idx.max[i])
		);
		if (named != 0 && (named < 0 || !next.spells.count(static_cast<uint32>(named)))) {
			Add(
				out, strict, kDomainSpells, key, fmt::format("effect slot {} (effect {})", i + 1, effect),
				fmt::format("spell {} does not exist (or is retired)", named)
			);
		}
	}

	if (next.items_known) {
		for (int i = 0; i < 4; ++i) {
			const std::pair<std::string, int> reagents[] = {
				{fmt::format("components{}", i + 1), idx.components[i]},
				{fmt::format("NoexpendReagent{}", i + 1), idx.noexpend[i]},
			};
			for (const auto& [column, field] : reagents) {
				const int64 item = FieldInt(f, field);
				if (item != 0 && item != -1 && (item < 0 || !next.items.count(static_cast<uint32>(item)))) {
					Add(out, strict, kDomainSpells, key, column, fmt::format("item {} does not exist (or is retired)", item));
				}
			}
		}
	}

	const int64 recourse = FieldInt(f, idx.recourse);
	if (recourse != 0 && (recourse < 0 || !next.spells.count(static_cast<uint32>(recourse)))) {
		Add(out, strict, kDomainSpells, key, "RecourseLink", fmt::format("spell {} does not exist (or is retired)", recourse));
	}

	return Errors(out) == before;
}

void SpellReferences(std::string_view payload, std::vector<uint32>* items, std::vector<uint32>* spells)
{
	const auto& idx = SpellFieldIndex();
	const auto  f   = SplitFields(payload);
	if (items) {
		for (int i = 0; i < 4; ++i) {
			for (const int field : {idx.components[i], idx.noexpend[i]}) {
				const int64 item = FieldInt(f, field);
				if (item > 0) {
					items->push_back(static_cast<uint32>(item));
				}
			}
		}
	}
	if (spells) {
		const int64 recourse = FieldInt(f, idx.recourse);
		if (recourse > 0) {
			spells->push_back(static_cast<uint32>(recourse));
		}
		for (int i = 0; i < 12; ++i) {
			const int64 named = EffectSpellId(
				static_cast<int>(FieldInt(f, idx.effectid[i])), FieldInt(f, idx.base[i]), FieldInt(f, idx.limit[i]),
				FieldInt(f, idx.max[i])
			);
			if (named > 0) {
				spells->push_back(static_cast<uint32>(named));
			}
		}
	}
}

bool CheckDamageShield(uint32 spell_id, RowClass cls, const NextIds& next, Findings& out)
{
	if (next.spells.count(spell_id)) {
		return true;
	}
	Add(
		out, Strict(cls), kDomainSpellServer, std::to_string(spell_id), "spellid",
		fmt::format("spell {} does not exist (or is retired)", spell_id)
	);
	return !Strict(cls);
}

// ---- Retirements -----------------------------------------------------------------------------------------------

const std::vector<ReferenceSource>& ReferenceSources()
{
	static const std::vector<ReferenceSource> sources = {
		// what names an item
		{kDomainItems, "lootdrop_entries", "item_id", false, false},
		{kDomainItems, "merchantlist", "item", false, false},
		{kDomainItems, "tradeskill_recipe_entries", "item_id", false, false},
		{kDomainItems, "starting_items", "item_id", false, false},
		{kDomainItems, "ground_spawns", "item", false, false},
		{kDomainItems, "forage", "Itemid", false, false},
		{kDomainItems, "fishing", "Itemid", false, false},
		{kDomainItems, "task_activities", "item_id_list", true, false},
		{kDomainItems, "tasks", "reward_id_list", true, false},
		{kDomainItems, "alternate_currency", "item_id", false, false},
		{kDomainItems, "doors", "keyitem", false, false},
		{kDomainItems, "hs_fellowship_kits", "material_item_id", false, false},
		{kDomainItems, "hs_quest_handin", "item_id", false, false},
		{kDomainItems, "hs_quest_action", "JSON_EXTRACT(`args`, '$.item')", false, true},
		{kDomainItems, "hs_quest_action", "JSON_EXTRACT(`args`, '$.items')", false, true},
		// what names a spell (other spells' RecourseLink and effect slots, and AA rank effects, are read apart)
		{kDomainSpells, "items", "clickeffect", false, false},
		{kDomainSpells, "items", "proceffect", false, false},
		{kDomainSpells, "items", "worneffect", false, false},
		{kDomainSpells, "items", "focuseffect", false, false},
		{kDomainSpells, "items", "scrolleffect", false, false},
		{kDomainSpells, "items", "bardeffect", false, false},
		{kDomainSpells, "aa_ranks", "spell", false, false},
		{kDomainSpells, "npc_spells_entries", "spellid", false, false},
		{kDomainSpells, "bot_spells_entries", "spell_id", false, false},
		{kDomainSpells, "merc_spell_list_entries", "spell_id", false, false},
		{kDomainSpells, "task_activities", "spell_list", true, false},
		{kDomainSpells, "damageshieldtypes", "spellid", false, false},
		{kDomainSpells, "hs_fellowship_kits", "spell_id", false, false},
		{kDomainSpells, "hs_quest_cond", "JSON_EXTRACT(`args`, '$.spell')", false, true},
		{kDomainSpells, "hs_quest_action", "JSON_EXTRACT(`args`, '$.spell')", false, true},
	};
	return sources;
}

std::string ReferenceSql(const ReferenceSource& src, const std::string& in_list)
{
	const std::string column = src.json ? src.column : fmt::format("`{}`", src.column);
	return src.json || src.list
		? fmt::format("SELECT {0} FROM `{1}` WHERE {0} IS NOT NULL AND {0} <> ''", column, src.table)
		: fmt::format("SELECT DISTINCT {0} FROM `{1}` WHERE {0} IN ({2})", column, src.table, in_list);
}

std::string AaRankEffectsSql()
{
	std::vector<std::string> effects;
	for (const auto& e : SpellIdEffects()) {
		effects.push_back(std::to_string(e.effect));
	}
	return fmt::format(
		"SELECT `effect_id`, `base1`, `base2` FROM `aa_rank_effects` WHERE `effect_id` IN ({})",
		Strings::Implode(",", effects)
	);
}

std::vector<uint32> ListIds(std::string_view text)
{
	std::vector<uint32> ids;
	size_t              i = 0;
	while (i < text.size()) {
		if (text[i] < '0' || text[i] > '9') {
			++i;
			continue;
		}
		const bool negative = i > 0 && text[i - 1] == '-';
		size_t     j        = i;
		uint64     v        = 0;
		while (j < text.size() && text[j] >= '0' && text[j] <= '9') {
			v = std::min<uint64>(v * 10 + static_cast<uint64>(text[j] - '0'), 0xffffffffull);
			++j;
		}
		if (j < text.size() && text[j] == '.') {
			// a number with a fraction is not an id
			++j;
			while (j < text.size() && text[j] >= '0' && text[j] <= '9') {
				++j;
			}
		}
		else if (v > 0 && !negative) {
			ids.push_back(static_cast<uint32>(v));
		}
		i = j;
	}
	return ids;
}

size_t CheckRetirements(uint8 domain, const std::vector<uint32>& deleted, const std::vector<Reference>& refs, Findings& out)
{
	std::unordered_map<uint32, std::vector<std::string>> named;
	for (const auto& r : refs) {
		if (r.domain != domain) {
			continue;
		}
		auto& tables = named[r.id];
		if (std::find(tables.begin(), tables.end(), r.table) == tables.end()) {
			tables.push_back(r.table);
		}
	}
	size_t refused = 0;
	for (const auto id : deleted) {
		const auto it = named.find(id);
		if (it == named.end()) {
			continue;
		}
		++refused;
		Add(
			out, true, domain, std::to_string(id), "",
			fmt::format("cannot be retired while content names it ({}): change those rows first", Strings::Implode(", ", it->second))
		);
	}
	return refused;
}

} // namespace hs::content
