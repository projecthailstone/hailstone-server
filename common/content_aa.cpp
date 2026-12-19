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
#include "common/content_aa.h"

#include "common/content_history.h"
#include "common/database.h"
#include "common/repositories/aa_ability_repository.h"
#include "common/repositories/aa_rank_effects_repository.h"
#include "common/repositories/aa_rank_prereqs_repository.h"
#include "common/repositories/aa_ranks_repository.h"
#include "common/strings.h"

#include "fmt/format.h"

#include <algorithm>
#include <set>
#include <tuple>
#include <unordered_map>

namespace hs::content {

namespace {

struct AaTable {
	uint8                    domain;
	const char*              table;
	const char*              key;
	const char*              order; // multi-row keys: the order of their rows in the hash ("" one row per key)
	std::vector<std::string> columns;
};

const AaTable* FindAaTable(uint8 domain)
{
	static const std::vector<AaTable> tables = {
		{kDomainAaAbility, "aa_ability", "id", "", AaAbilityRepository::Columns()},
		{kDomainAaRank, "aa_ranks", "id", "", AaRanksRepository::Columns()},
		{kDomainAaRankEffect, "aa_rank_effects", "rank_id", "`slot`, `effect_id`", AaRankEffectsRepository::Columns()},
		{kDomainAaRankPrereq, "aa_rank_prereqs", "rank_id", "`aa_id`, `points`", AaRankPrereqsRepository::Columns()},
	};
	for (const auto& t : tables) {
		if (t.domain == domain) {
			return &t;
		}
	}
	return nullptr;
}

// The columns of one row joined as the items' hash joins them (content_validate.cpp HashExpr).
std::string RowText(const std::vector<std::string>& columns)
{
	std::vector<std::string> parts;
	for (const auto& c : columns) {
		parts.push_back(fmt::format("IFNULL(CAST(`{}` AS CHAR), 0x00)", c));
	}
	return fmt::format("CONCAT_WS(0x1f, {})", Strings::Implode(", ", parts));
}

std::string Fold(const std::string& md5_text)
{
	return fmt::format("CONV(LEFT({}, 16), 16, 10)", md5_text);
}

// The hash of a key's rows, as an aggregate over them (multi-row tables).
std::string GroupHash(const AaTable& t)
{
	return Fold(fmt::format("MD5(GROUP_CONCAT(MD5({}) ORDER BY {} SEPARATOR ','))", RowText(t.columns), t.order));
}

int64 Int(const HistoryRow& row, std::string_view column)
{
	const auto* v = FindHistoryValue(row, column);
	return v && *v ? Strings::ToBigInt(**v) : 0;
}

std::string Text(const HistoryRow& row, std::string_view column)
{
	const auto* v = FindHistoryValue(row, column);
	return v && *v ? **v : std::string();
}

bool Same(const AaData::Ability& a, const AaData::Ability& b)
{
	return std::tie(
			   a.id, a.category, a.classes, a.races, a.drakkin_heritage, a.deities, a.status, a.type, a.charges,
			   a.first_rank_id, a.grant_only, a.enabled, a.reset_on_death, a.auto_grant_enabled, a.name) ==
		std::tie(
			   b.id, b.category, b.classes, b.races, b.drakkin_heritage, b.deities, b.status, b.type, b.charges,
			   b.first_rank_id, b.grant_only, b.enabled, b.reset_on_death, b.auto_grant_enabled, b.name);
}

bool Same(const AaData::Rank& a, const AaData::Rank& b)
{
	return std::tie(
			   a.id, a.upper_hotkey_sid, a.lower_hotkey_sid, a.title_sid, a.desc_sid, a.cost, a.level_req, a.spell,
			   a.spell_type, a.recast_time, a.expansion, a.prev_id, a.next_id) ==
		std::tie(
			   b.id, b.upper_hotkey_sid, b.lower_hotkey_sid, b.title_sid, b.desc_sid, b.cost, b.level_req, b.spell,
			   b.spell_type, b.recast_time, b.expansion, b.prev_id, b.next_id);
}

bool Same(const AaData::Effect& a, const AaData::Effect& b)
{
	return std::tie(a.rank_id, a.slot, a.effect_id, a.base1, a.base2) ==
		std::tie(b.rank_id, b.slot, b.effect_id, b.base1, b.base2);
}

bool Same(const AaData::Prereq& a, const AaData::Prereq& b)
{
	return std::tie(a.rank_id, a.aa_id, a.points) == std::tie(b.rank_id, b.aa_id, b.points);
}

template <typename T>
bool SameList(const std::vector<const T*>& a, const std::vector<const T*>& b)
{
	if (a.size() != b.size()) {
		return false;
	}
	for (size_t i = 0; i < a.size(); ++i) {
		if (!Same(*a[i], *b[i])) {
			return false;
		}
	}
	return true;
}

// One version's rows by id, for the lookups below.
struct AaIndex {
	std::map<uint32, const AaData::Ability*>               abilities;
	std::unordered_map<int64, const AaData::Rank*>         ranks;
	std::unordered_map<uint32, std::vector<const AaData::Effect*>> effects;
	std::unordered_map<uint32, std::vector<const AaData::Prereq*>> prereqs;

	explicit AaIndex(const AaData& aa)
	{
		for (const auto& a : aa.abilities) {
			abilities[a.id] = &a;
		}
		for (const auto& r : aa.ranks) {
			ranks[r.id] = &r;
		}
		for (const auto& e : aa.effects) {
			effects[e.rank_id].push_back(&e);
		}
		for (const auto& p : aa.prereqs) {
			prereqs[p.rank_id].push_back(&p);
		}
	}

	const AaData::Rank* Rank(int64 id) const
	{
		const auto it = ranks.find(id);
		return it == ranks.end() ? nullptr : it->second;
	}

	// The ranks on an ability's chain from first_rank_id, following next_id, stopping at a missing rank or a repeat.
	std::vector<uint32> Chain(const AaData::Ability& a) const
	{
		std::vector<uint32> out;
		std::set<int64>     seen;
		int64               at = a.first_rank_id;
		while (at > 0 && !seen.count(at)) {
			const auto* r = Rank(at);
			if (!r) {
				break;
			}
			seen.insert(at);
			out.push_back(r->id);
			at = r->next_id;
		}
		return out;
	}
};

void SortAa(AaData& aa)
{
	std::stable_sort(aa.abilities.begin(), aa.abilities.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
	std::stable_sort(aa.ranks.begin(), aa.ranks.end(), [](const auto& a, const auto& b) { return a.id < b.id; });
	std::stable_sort(aa.effects.begin(), aa.effects.end(), [](const auto& a, const auto& b) {
		return std::tie(a.rank_id, a.slot) < std::tie(b.rank_id, b.slot);
	});
	std::stable_sort(aa.prereqs.begin(), aa.prereqs.end(), [](const auto& a, const auto& b) {
		return std::tie(a.rank_id, a.aa_id) < std::tie(b.rank_id, b.aa_id);
	});
}

} // namespace

// ---- Hashing ----

namespace {

// The journal's hash query, over every key or (where given) one: one builder, so a key's hash is the journal's.
std::string HashSql(const AaTable& t, const std::string& where)
{
	if (!*t.order) {
		return fmt::format("SELECT `{}`, {} FROM `{}`{}", t.key, Fold(fmt::format("MD5({})", RowText(t.columns))), t.table, where);
	}
	return fmt::format("SELECT `{}`, {} FROM `{}`{} GROUP BY `{}`", t.key, GroupHash(t), t.table, where, t.key);
}

} // namespace

std::string AaHashSql(uint8 domain)
{
	const auto* t = FindAaTable(domain);
	return t ? HashSql(*t, std::string()) : std::string();
}

std::string AaKeyHashSql(uint8 domain, const std::string& key)
{
	const auto* t      = FindAaTable(domain);
	const auto  digits = key.substr(!key.empty() && key[0] == '-' ? 1 : 0);
	if (!t || digits.empty() || digits.size() > 10 || digits.find_first_not_of("0123456789") != std::string::npos) {
		return {};
	}
	return HashSql(*t, fmt::format(" WHERE `{}` = {}", t->key, key));
}

std::string AaHashExpr(uint8 domain)
{
	const auto* t = FindAaTable(domain);
	if (!t) {
		return {};
	}
	if (!*t->order) {
		return Fold(fmt::format("MD5({})", RowText(t->columns)));
	}
	// over the outer row's key: the inner table is aliased, so its bare columns are its own
	return fmt::format(
		"(SELECT {} FROM `{}` AS `hs_g` WHERE `hs_g`.`{}` = `{}`.`{}`)", GroupHash(*t), t->table, t->key, t->table, t->key
	);
}

bool ReadAaKeyHash(Database& db, uint8 domain, const std::string& key, std::optional<uint64>& hash, std::string& error)
{
	hash.reset();
	const auto sql = AaKeyHashSql(domain, key);
	if (sql.empty()) {
		error = fmt::format("no AA journal key {}:{}", domain, key);
		return false;
	}
	const auto* t = FindAaTable(domain);
	auto r = db.QueryDatabase(sql, false);
	if (!r.Success()) {
		error = fmt::format("{} could not be hashed: {}", t->table, r.ErrorMessage());
		return false;
	}
	if (auto row = r.begin(); row != r.end()) {
		hash = SqlHash(row[1]);
	}
	return true;
}

bool ReadAaHashes(Database& db, Rows& rows, std::string& error)
{
	const size_t had = rows.size();
	for (const uint8 d : {kDomainAaAbility, kDomainAaRank, kDomainAaRankEffect, kDomainAaRankPrereq}) {
		auto r = db.QueryDatabase(AaHashSql(d), false);
		if (!r.Success()) {
			error = fmt::format("{} could not be hashed: {}", FindAaTable(d)->table, r.ErrorMessage());
			rows.resize(had);
			return false;
		}
		rows.reserve(rows.size() + r.RowCount());
		for (auto row = r.begin(); row != r.end(); ++row) {
			rows.push_back(HashedRow(d, row[0] ? row[0] : "", SqlHash(row[1])));
		}
	}
	return true;
}

// ---- The rows a version holds ----

bool AaJournaled(const State& state)
{
	const auto it = state.rows.lower_bound(RowKey{kDomainAaAbility, std::string()});
	return it != state.rows.end() && AaDomain(it->first.first);
}

bool AaChangedAfter(const State& state, uint32 v)
{
	for (auto it = state.rows.lower_bound(RowKey{kDomainAaAbility, std::string()});
		it != state.rows.end() && AaDomain(it->first.first); ++it) {
		if (it->second.version > v) {
			return true;
		}
	}
	return false;
}

bool HistoryAa(uint8 domain, const std::string& json, AaData& out, std::string& error)
{
	std::vector<HistoryRow> rows;
	if (!ParseHistoryJson(json, rows, error)) {
		return false;
	}
	for (const auto& row : rows) {
		switch (domain) {
		case kDomainAaAbility: {
			AaData::Ability a;
			a.id                 = static_cast<uint32>(Int(row, "id"));
			a.name               = Text(row, "name");
			a.category           = static_cast<int32>(Int(row, "category"));
			a.classes            = static_cast<int32>(Int(row, "classes"));
			a.races              = static_cast<int32>(Int(row, "races"));
			a.drakkin_heritage   = static_cast<int32>(Int(row, "drakkin_heritage"));
			a.deities            = static_cast<int32>(Int(row, "deities"));
			a.status             = static_cast<int32>(Int(row, "status"));
			a.type               = static_cast<int32>(Int(row, "type"));
			a.charges            = static_cast<int32>(Int(row, "charges"));
			a.grant_only         = static_cast<uint8>(Int(row, "grant_only"));
			a.first_rank_id      = static_cast<int32>(Int(row, "first_rank_id"));
			a.enabled            = static_cast<uint8>(Int(row, "enabled"));
			a.reset_on_death     = static_cast<uint8>(Int(row, "reset_on_death"));
			a.auto_grant_enabled = static_cast<uint8>(Int(row, "auto_grant_enabled"));
			out.abilities.push_back(std::move(a));
			break;
		}
		case kDomainAaRank: {
			AaData::Rank r;
			r.id               = static_cast<uint32>(Int(row, "id"));
			r.upper_hotkey_sid = static_cast<int32>(Int(row, "upper_hotkey_sid"));
			r.lower_hotkey_sid = static_cast<int32>(Int(row, "lower_hotkey_sid"));
			r.title_sid        = static_cast<int32>(Int(row, "title_sid"));
			r.desc_sid         = static_cast<int32>(Int(row, "desc_sid"));
			r.cost             = static_cast<int32>(Int(row, "cost"));
			r.level_req        = static_cast<int32>(Int(row, "level_req"));
			r.spell            = static_cast<int32>(Int(row, "spell"));
			r.spell_type       = static_cast<int32>(Int(row, "spell_type"));
			r.recast_time      = static_cast<int32>(Int(row, "recast_time"));
			r.expansion        = static_cast<int32>(Int(row, "expansion"));
			r.prev_id          = static_cast<int32>(Int(row, "prev_id"));
			r.next_id          = static_cast<int32>(Int(row, "next_id"));
			out.ranks.push_back(r);
			break;
		}
		case kDomainAaRankEffect:
			out.effects.push_back(
				{static_cast<uint32>(Int(row, "rank_id")), static_cast<uint32>(Int(row, "slot")),
				 static_cast<int32>(Int(row, "effect_id")), static_cast<int32>(Int(row, "base1")),
				 static_cast<int32>(Int(row, "base2"))}
			);
			break;
		case kDomainAaRankPrereq:
			out.prereqs.push_back(
				{static_cast<uint32>(Int(row, "rank_id")), static_cast<int32>(Int(row, "aa_id")),
				 static_cast<int32>(Int(row, "points"))}
			);
			break;
		default:
			error = fmt::format("domain {} is not an AA domain", domain);
			return false;
		}
	}
	return true;
}

bool AaForState(
	const AaData& tables, const State& target, const std::map<RowKey, std::string>& held, AaData& out,
	std::string& error)
{
	out = AaData{};
	if (!AaJournaled(target)) {
		out = tables;
		SortAa(out);
		return true;
	}
	const auto take = [&](uint8 domain, uint32 id) {
		const RowKey key{domain, std::to_string(id)};
		if (held.count(key)) {
			return false;
		}
		const auto st = target.rows.find(key);
		return st != target.rows.end() && !st->second.deleted;
	};
	for (const auto& a : tables.abilities) {
		if (take(kDomainAaAbility, a.id)) {
			out.abilities.push_back(a);
		}
	}
	for (const auto& r : tables.ranks) {
		if (take(kDomainAaRank, r.id)) {
			out.ranks.push_back(r);
		}
	}
	for (const auto& e : tables.effects) {
		if (take(kDomainAaRankEffect, e.rank_id)) {
			out.effects.push_back(e);
		}
	}
	for (const auto& p : tables.prereqs) {
		if (take(kDomainAaRankPrereq, p.rank_id)) {
			out.prereqs.push_back(p);
		}
	}
	for (const auto& [key, json] : held) {
		if (!AaDomain(key.first)) {
			continue;
		}
		const auto st = target.rows.find(key);
		if (st == target.rows.end() || st->second.deleted) {
			continue; // not a row of this version
		}
		if (!HistoryAa(key.first, json, out, error)) {
			error = fmt::format("the history of {} {}: {}", DomainName(key.first), key.second, error);
			return false;
		}
	}
	SortAa(out);
	return true;
}

// ---- Validation ----

size_t CheckAa(const AaData& next, const AaCheckContext& ctx, Findings& out)
{
	const size_t had_errors = static_cast<size_t>(std::count_if(out.begin(), out.end(), [](const Finding& f) { return f.error; }));
	const AaIndex index(next);

	const auto class_of = [&](uint8 domain, uint32 id) -> std::optional<RowClass> {
		return ctx.class_of ? ctx.class_of(domain, std::to_string(id)) : std::optional<RowClass>(RowClass::kBaseline);
	};
	const auto judged = [&](const std::optional<RowClass>& c) {
		return c && (*c != RowClass::kUnchanged || ctx.check_all);
	};
	const auto strict = [](const std::optional<RowClass>& c) { return c && Strict(*c); };
	const auto key    = [](int64 id) { return std::to_string(id); };

	// the rows zones build their maps from: AA::BuildAlternateAdvancement refuses them, and a zone would keep its old
	// maps (or boot with none), when any of these is empty (no AA rows at all is a server without AAs)
	if (!next.abilities.empty() || !next.ranks.empty() || !next.effects.empty() || !next.prereqs.empty()) {
		const bool any_enabled = std::any_of(next.abilities.begin(), next.abilities.end(), [](const AaData::Ability& a) {
			return AaEnabled(a);
		});
		const std::tuple<bool, uint8, const char*> required[] = {
			{any_enabled, kDomainAaAbility, "no enabled ability is left"},
			{!next.ranks.empty(), kDomainAaRank, "no rank is left"},
			{!next.effects.empty(), kDomainAaRankEffect, "no rank effect is left"},
			{!next.prereqs.empty(), kDomainAaRankPrereq, "no rank prerequisite is left"},
		};
		for (const auto& [ok, domain, what] : required) {
			if (!ok) {
				Add(out, ctx.touched, domain, "(all)", "",
					fmt::format("{}: zones build no AA maps without one (every player would lose every AA)", what));
			}
		}
	}

	// abilities and their chains. Every walk runs to its end, and every ability that walks a rank is kept, so a rank
	// on two chains is found whichever ability has the lower id and whichever of them changed.
	struct Walk {
		uint32                                           id      = 0;
		bool                                             judged  = false;
		bool                                             strict  = false;
		std::vector<std::pair<std::string, std::string>> problems;   // column, reason
		std::vector<std::pair<int64, std::string>>       prev_wrong; // rank, reason
		std::vector<int64>                               ranks;      // in chain order
	};
	std::vector<Walk>                         walks;
	std::map<int64, std::vector<size_t>>      walkers; // rank -> the walks that passed it, in ability id order
	for (const auto& [id, a] : index.abilities) {
		const auto cls = class_of(kDomainAaAbility, id);
		if (judged(cls) && (a->classes & ~kAaClassBits) != 0) {
			Add(out, strict(cls), kDomainAaAbility, key(id), "classes",
				fmt::format("{:#x} has bits past class 16 (only 0xffff may be set)", static_cast<uint32>(a->classes)));
		}
		if (judged(cls) && a->enabled > 1) {
			Add(out, strict(cls), kDomainAaAbility, key(id), "enabled",
				fmt::format("{} is neither 0 nor 1 (zones build only an ability with enabled = 1)", static_cast<int>(a->enabled)));
		}
		if (!AaEnabled(*a)) {
			continue;
		}
		// the walk, with what it found; judged at the strictest of the ability and the ranks it passed
		Walk w;
		w.id     = id;
		w.judged = judged(cls);
		w.strict = strict(cls);
		std::set<int64> seen;
		int64       at   = a->first_rank_id;
		int64       prev = -1;
		if (!index.Rank(at)) {
			w.problems.emplace_back("first_rank_id", fmt::format("rank {} does not exist", at));
		}
		while (at != -1 && w.problems.empty()) {
			const auto* r = index.Rank(at);
			if (!r) {
				w.problems.emplace_back("", fmt::format("rank {} (next_id of rank {}) does not exist", at, prev));
				break;
			}
			const auto rcls = class_of(kDomainAaRank, r->id);
			w.judged        = w.judged || judged(rcls);
			w.strict        = w.strict || strict(rcls);
			if (seen.count(at)) {
				w.problems.emplace_back("", fmt::format("its ranks loop (rank {} comes back)", at));
				break;
			}
			seen.insert(at);
			w.ranks.push_back(at);
			if (r->prev_id != prev) {
				w.prev_wrong.emplace_back(at, fmt::format("prev_id {} does not match its chain (rank {} comes before it)", r->prev_id, prev));
			}
			prev = at;
			at   = r->next_id;
			if (at == 0) {
				break; // 0 ends a chain as -1 does (the loader finds no rank 0)
			}
		}
		for (const auto rank : w.ranks) {
			walkers[rank].push_back(walks.size());
		}
		walks.push_back(std::move(w));
	}
	for (const auto& w : walks) {
		if (!w.judged) {
			continue;
		}
		for (const auto& [column, reason] : w.problems) {
			Add(out, w.strict, kDomainAaAbility, key(w.id), column, reason);
		}
		for (const auto& [rank, reason] : w.prev_wrong) {
			Add(out, w.strict, kDomainAaRank, key(rank), "prev_id", reason);
		}
	}
	// a rank on two or more chains: judged when any of the abilities sharing it is (at the strictest of them), and
	// told on each of them, once per other ability, at the first rank they share
	std::set<std::pair<uint32, uint32>> told; // ability, other ability
	for (const auto& [rank, list] : walkers) {
		if (list.size() < 2) {
			continue;
		}
		bool group_judged = false;
		bool group_strict = false;
		for (const auto i : list) {
			group_judged = group_judged || walks[i].judged;
			group_strict = group_strict || walks[i].strict;
		}
		if (!group_judged) {
			continue;
		}
		for (const auto i : list) {
			for (const auto j : list) {
				if (i == j || !told.emplace(walks[i].id, walks[j].id).second) {
					continue;
				}
				Add(out, group_strict, kDomainAaAbility, key(walks[i].id), "",
					fmt::format("rank {} on its chain is on the chain of ability {} too (a rank belongs to one ability)",
						rank, walks[j].id));
			}
		}
	}

	for (const auto& r : next.ranks) {
		const auto cls = class_of(kDomainAaRank, r.id);
		if (!judged(cls)) {
			continue;
		}
		const bool s = strict(cls);
		if (r.id < 1 || static_cast<int64>(r.id) > kMaxAaRankId) {
			Add(out, s, kDomainAaRank, key(r.id), "id", fmt::format("must be 1 to {} (the client's AA window)", kMaxAaRankId));
		}
		if (r.spell_type < 0 || r.spell_type > kMaxAaTimer) {
			Add(out, s, kDomainAaRank, key(r.id), "spell_type",
				fmt::format("timer {} is not 0 to {} (the client keeps 100 timers)", r.spell_type, kMaxAaTimer));
		}
		if (ctx.spells && r.spell != 0 && r.spell != -1 && (r.spell < 0 || !ctx.spells->count(static_cast<uint32>(r.spell)))) {
			Add(out, s, kDomainAaRank, key(r.id), "spell", fmt::format("spell {} does not exist", r.spell));
		}
		if (ctx.strings && (s || ctx.check_all)) {
			const std::tuple<const char*, int32, int32> sids[] = {
				{"title_sid", kAaStrTitle, r.title_sid}, {"desc_sid", kAaStrDesc, r.desc_sid},
				{"upper_hotkey_sid", kAaStrUpperHotkey, r.upper_hotkey_sid},
				{"lower_hotkey_sid", kAaStrLowerHotkey, r.lower_hotkey_sid},
			};
			for (const auto& [column, type, sid] : sids) {
				if (sid != -1 && !ctx.strings->count({type, sid})) {
					Add(out, false, kDomainAaRank, key(r.id), column,
						fmt::format("no db_str row of type {} and id {} (it shows blank)", type, sid));
				}
			}
		}
	}

	if (ctx.spells) {
		for (const auto& [rank, list] : index.effects) {
			const auto cls = class_of(kDomainAaRankEffect, rank);
			if (!judged(cls)) {
				continue;
			}
			for (const auto* e : list) {
				const auto named = EffectSpellId(e->effect_id, e->base1, e->base2, 0);
				if (named > 0 && !ctx.spells->count(static_cast<uint32>(named))) {
					Add(out, strict(cls), kDomainAaRankEffect, key(rank), fmt::format("slot {}", e->slot),
						fmt::format("effect {} names spell {}, which does not exist", e->effect_id, named));
				}
			}
		}
	}

	for (const auto& [rank, list] : index.prereqs) {
		const auto cls = class_of(kDomainAaRankPrereq, rank);
		if (!judged(cls)) {
			continue;
		}
		for (const auto* p : list) {
			if (p->aa_id > 0 && !index.abilities.count(static_cast<uint32>(p->aa_id))) {
				Add(out, strict(cls), kDomainAaRankPrereq, key(rank), "aa_id",
					fmt::format("ability {} does not exist", p->aa_id));
			}
		}
	}

	const size_t errors = static_cast<size_t>(std::count_if(out.begin(), out.end(), [](const Finding& f) { return f.error; }));
	return errors - had_errors;
}

size_t CheckAaDeletes(const State& journal, const State& next, const Changes& changes, Findings& out)
{
	size_t refused = 0;
	for (const auto& key : changes.keys) {
		if (key.first != kDomainAaAbility && key.first != kDomainAaRank) {
			continue;
		}
		const auto it  = next.rows.find(key);
		const auto old = journal.rows.find(key);
		if (it == next.rows.end() || !it->second.deleted || old == journal.rows.end() || old->second.deleted) {
			continue;
		}
		Add(out, true, key.first, key.second, "",
			key.first == kDomainAaAbility
				? "an applied ability cannot be deleted: put the row back and disable it (enabled = 0)"
				: "an applied rank cannot be deleted: put the row back and disable its ability (enabled = 0)");
		++refused;
	}
	return refused;
}

// ---- Zones ----

std::vector<uint32> AaChangedAbilities(const AaData& before, const AaData& after)
{
	const AaIndex b(before), a(after);

	const auto rank_changed = [&](uint32 id) {
		const auto* rb = b.Rank(id);
		const auto* ra = a.Rank(id);
		if (!rb || !ra) {
			return rb != ra;
		}
		if (!Same(*rb, *ra)) {
			return true;
		}
		static const std::vector<const AaData::Effect*> no_effects;
		static const std::vector<const AaData::Prereq*> no_prereqs;
		const auto eb = b.effects.find(id);
		const auto ea = a.effects.find(id);
		const auto pb = b.prereqs.find(id);
		const auto pa = a.prereqs.find(id);
		return !SameList(eb == b.effects.end() ? no_effects : eb->second, ea == a.effects.end() ? no_effects : ea->second) ||
			!SameList(pb == b.prereqs.end() ? no_prereqs : pb->second, pa == a.prereqs.end() ? no_prereqs : pa->second);
	};

	std::set<uint32> ids;
	for (const auto& [id, ab] : b.abilities) {
		ids.insert(id);
	}
	for (const auto& [id, ab] : a.abilities) {
		ids.insert(id);
	}
	std::vector<uint32> out;
	for (const auto id : ids) {
		const auto ib = b.abilities.find(id);
		const auto ia = a.abilities.find(id);
		if (ib == b.abilities.end() || ia == a.abilities.end() || !Same(*ib->second, *ia->second)) {
			out.push_back(id);
			continue;
		}
		std::set<uint32> ranks;
		for (const auto r : b.Chain(*ib->second)) {
			ranks.insert(r);
		}
		for (const auto r : a.Chain(*ia->second)) {
			ranks.insert(r);
		}
		if (std::any_of(ranks.begin(), ranks.end(), rank_changed)) {
			out.push_back(id);
		}
	}
	return out;
}

bool AaNeedsTableReset(const AaData& before, const AaData& after)
{
	const AaIndex b(before), a(after);
	const auto    narrowed = [](int32 was, int32 now) { return (static_cast<uint32>(was) & ~static_cast<uint32>(now)) != 0; };

	for (const auto& [id, ab] : b.abilities) {
		if (!AaEnabled(*ab)) {
			continue; // zones never sent it
		}
		const auto it = a.abilities.find(id);
		if (it == a.abilities.end() || !AaEnabled(*it->second)) {
			return true;
		}
		const auto& aa = *it->second;
		if (aa.first_rank_id != ab->first_rank_id || narrowed(ab->classes, aa.classes) ||
			narrowed(ab->races, aa.races) || narrowed(ab->deities, aa.deities) ||
			narrowed(ab->drakkin_heritage, aa.drakkin_heritage) || aa.status > ab->status ||
			aa.category != ab->category) {
			return true;
		}
		const auto       chain_after = a.Chain(aa);
		const std::set<uint32> kept(chain_after.begin(), chain_after.end());
		for (const auto r : b.Chain(*ab)) {
			if (!kept.count(r)) {
				return true;
			}
			const auto* rb = b.Rank(r);
			const auto* ra = a.Rank(r);
			if (rb && ra && rb->expansion != ra->expansion) {
				return true;
			}
		}
	}
	return false;
}

} // namespace hs::content
