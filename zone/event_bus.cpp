#include "zone/event_bus.h"

#include <algorithm>
#include <exception>

namespace hs {

namespace {

constexpr std::string_view kSourceNames[] = {"npc", "player", "item", "spell", "encounter", "bot", "merc", "zone", ""};
static_assert(std::size(kSourceNames) == static_cast<std::size_t>(EventSource::Count));

struct HookName {
	int event;
	EventSource shown_as; // only for the name's first part: every hook's source is Hook
	std::string_view name;
};
constexpr HookName kHookNames[] = {
	{HOOK_BOT_AI_TICK, EventSource::Bot, "bot.ai_tick"},
	{HOOK_BOT_CHOOSE_TARGET, EventSource::Bot, "bot.choose_target"},
	{HOOK_BOT_CHOOSE_SPELL, EventSource::Bot, "bot.choose_spell"},
	{HOOK_BOT_GROUP_JOIN, EventSource::Bot, "bot.group_join"},
	{HOOK_BOT_GROUP_LEAVE, EventSource::Bot, "bot.group_leave"},
	{HOOK_BOT_SPAWN, EventSource::Bot, "bot.spawn"},
	{HOOK_BOT_STORE, EventSource::Bot, "bot.store"},
	{HOOK_COMBAT_DAMAGE, EventSource::Hook, "combat.damage"},
	{HOOK_ADDON_MESSAGE, EventSource::Hook, "addon.message"},
	{HOOK_ADDON_CROSS_ZONE, EventSource::Hook, "addon.cross_zone"},
	{HOOK_ZONE_BOOT, EventSource::Zone, "zone.boot"},
	{HOOK_ZONE_SHUTDOWN, EventSource::Zone, "zone.shutdown"},
	{HOOK_PLAYER_RESUME, EventSource::Player, "player.resume"},
	{HOOK_ZONE_RESUMED, EventSource::Zone, "zone.resumed"},
};
static_assert(std::size(kHookNames) == _LargestHookEvent - _LargestEventID);

} // namespace

const char* const kFormulaNames[] = {
	"combat.hit_chance",     // CheckHitChance: 1 hits, 0 misses
	"combat.avoid_damage",   // AvoidDamage: 1 avoided
	"combat.mitigation",     // MeleeMitigation: change damage_done; any value skips the default
	"combat.damage_table",   // ApplyDamageTable: change damage_done; any value skips the default
	"combat.outgoing_hit",   // CommonOutgoingHitSuccess: change damage_done; any value skips the default
	"combat.critical",       // TryCriticalHit: change damage_done; any value skips the default
	"combat.damage_amount",  // CommonDamage: the damage dealt (the combat.damage hook may still cancel it)
	"combat.heal",           // HealDamage: the amount healed
	"xp.for_kill",           // GetExperienceForKill
	"xp.for_level",          // GetEXPForLevel
	"xp.aa_required",        // GetRequiredAAExperience
	"xp.set",                // SetEXP: the experience to set
	"xp.set_aa",             // SetAAEXP: the AA experience to set
	"loot.drop_chance",      // a loot table entry's chance, in hundredths of a percent (0 to 10000)
	"regen.hp",              // CalcHPRegen: per tick
	"regen.mana",            // CalcManaRegen: per tick
	"regen.endurance",       // CalcEnduranceRegen: per tick
	"spell.effect_value",    // CalcSpellEffectValue_formula
	"spell.immune",          // IsImmuneToSpell: 1 immune
	"faction.personal",      // UpdatePersonalFaction: the new value
};
const std::size_t kFormulaCount = std::size(kFormulaNames);

bool FormulaExists(std::string_view name)
{
	return std::any_of(kFormulaNames, kFormulaNames + kFormulaCount, [&](const char* n) { return name == n; });
}

std::string_view SourceName(EventSource source)
{
	auto i = static_cast<std::size_t>(source);
	return i < std::size(kSourceNames) ? kSourceNames[i] : std::string_view{};
}

std::string EventName(EventSource source, int event)
{
	if (event >= 0 && event < _LargestEventID) {
		if (source == EventSource::Hook || source == EventSource::Count) {
			return {};
		}
		return std::string(SourceName(source)) + "." + kQuestEventNames[event];
	}
	for (const auto& h : kHookNames) {
		if (h.event == event) {
			return std::string(h.name);
		}
	}
	return {};
}

std::optional<std::pair<EventSource, int>> ParseEventName(std::string_view name)
{
	for (const auto& h : kHookNames) {
		if (h.name == name) {
			return std::make_pair(EventSource::Hook, h.event);
		}
	}
	auto dot = name.find('.');
	if (dot == std::string_view::npos) {
		return std::nullopt;
	}
	auto source_name = name.substr(0, dot);
	auto event_name  = name.substr(dot + 1);
	for (std::size_t s = 0; s + 1 < std::size(kSourceNames); ++s) {
		if (kSourceNames[s] != source_name) {
			continue;
		}
		for (int e = 0; e < _LargestEventID; ++e) {
			if (event_name == kQuestEventNames[e]) {
				return std::make_pair(static_cast<EventSource>(s), e);
			}
		}
	}
	return std::nullopt;
}

std::vector<std::string> AllEventNames()
{
	std::vector<std::string> out;
	for (std::size_t s = 0; s + 1 < std::size(kSourceNames); ++s) {
		for (int e = 0; e < _LargestEventID; ++e) {
			out.push_back(EventName(static_cast<EventSource>(s), e));
		}
	}
	for (const auto& h : kHookNames) {
		out.emplace_back(h.name);
	}
	return out;
}

std::int64_t FormulaArgs::Get(std::string_view name, std::int64_t fallback) const
{
	for (const auto& [k, v] : values) {
		if (k == name) {
			return v;
		}
	}
	return fallback;
}

void FormulaArgs::Set(std::string_view name, std::int64_t value)
{
	for (auto& [k, v] : values) {
		if (k == name) {
			v = value;
			return;
		}
	}
	values.emplace_back(std::string(name), value);
}

std::size_t EventBus::Slot(EventSource source, int event)
{
	return static_cast<std::size_t>(source) * static_cast<std::size_t>(kEventCount) + static_cast<std::size_t>(event);
}

std::uint64_t EventBus::Subscribe(std::string_view name, EventHandler handler, int priority, EventFilter filter,
                                  std::string owner)
{
	auto parsed = ParseEventName(name);
	if (!parsed) {
		return 0;
	}
	return Subscribe(parsed->first, parsed->second, std::move(handler), priority, filter, std::move(owner));
}

std::uint64_t EventBus::Subscribe(EventSource source, int event, EventHandler handler, int priority,
                                  EventFilter filter, std::string owner)
{
	if (!handler || event < 0 || event >= kEventCount || source == EventSource::Count) {
		return 0;
	}
	if ((event >= _LargestEventID) != (source == EventSource::Hook)) {
		return 0;
	}
	auto sub      = std::make_shared<Sub>();
	sub->id       = next_id_++;
	sub->priority = priority;
	sub->order    = next_order_++;
	sub->filter   = filter;
	sub->owner    = std::move(owner);
	sub->handler  = std::move(handler);
	auto& list    = subs_[Slot(source, event)];
	auto at = std::upper_bound(list.begin(), list.end(), sub, [](const auto& a, const auto& b) {
		return a->priority != b->priority ? a->priority > b->priority : a->order < b->order;
	});
	list.insert(at, sub);
	return sub->id;
}

bool EventBus::Unsubscribe(std::uint64_t id)
{
	for (auto& [slot, list] : subs_) {
		for (auto it = list.begin(); it != list.end(); ++it) {
			if ((*it)->id == id) {
				(*it)->alive = false;
				list.erase(it);
				return true;
			}
		}
	}
	for (auto& [name, list] : formulas_) {
		for (auto it = list.begin(); it != list.end(); ++it) {
			if ((*it)->id == id) {
				(*it)->alive = false;
				list.erase(it);
				return true;
			}
		}
	}
	return false;
}

std::size_t EventBus::UnsubscribeOwner(std::string_view owner)
{
	std::size_t n = 0;
	auto drop = [&](auto& list) {
		auto end = std::remove_if(list.begin(), list.end(), [&](const auto& s) {
			if (s->owner != owner) {
				return false;
			}
			s->alive = false;
			++n;
			return true;
		});
		list.erase(end, list.end());
	};
	for (auto& [slot, list] : subs_) {
		drop(list);
	}
	for (auto& [name, list] : formulas_) {
		drop(list);
	}
	return n;
}

bool EventBus::Matches(const EventFilter& f, std::uint32_t npc_id, std::uint32_t item_id, std::int32_t spell_id) const
{
	return (f.npc_id == 0 || f.npc_id == npc_id) && (f.zone_id == 0 || f.zone_id == zone_id_) &&
	       (f.item_id == 0 || f.item_id == item_id) && (f.spell_id == 0 || f.spell_id == spell_id);
}

bool EventBus::Has(EventSource source, int event) const
{
	auto it = subs_.find(Slot(source, event));
	return it != subs_.end() && !it->second.empty();
}

bool EventBus::Has(EventSource source, int event, std::uint32_t npc_id, std::uint32_t item_id,
                   std::int32_t spell_id) const
{
	auto it = subs_.find(Slot(source, event));
	if (it == subs_.end()) {
		return false;
	}
	return std::any_of(it->second.begin(), it->second.end(),
	                   [&](const auto& s) { return Matches(s->filter, npc_id, item_id, spell_id); });
}

DispatchResult EventBus::Run(const EventArgs& args, bool before, int value)
{
	DispatchResult r;
	r.value = value;
	auto it = subs_.find(Slot(args.source, args.event));
	if (it == subs_.end() || it->second.empty()) {
		return r;
	}
	// A handler may subscribe or unsubscribe (itself, its add-on): the list is copied, and one taken out since is
	// skipped.
	auto list = it->second;
	if (++depth_ > 32) { // an event raised from its own handlers, without end
		--depth_;
		if (error_sink_) {
			error_sink_("", "event " + EventName(args.source, args.event) + " nested too deep");
		}
		return r;
	}
	for (const auto& s : list) {
		if (!s->alive || (s->priority >= 0) != before ||
		    !Matches(s->filter, args.npc_id, args.item_id, args.spell_id)) {
			continue;
		}
		HandlerResult hr;
		try {
			hr = s->handler(args);
		} catch (const std::exception& ex) {
			if (error_sink_) {
				error_sink_(s->owner, ex.what());
			}
			continue;
		}
		r.handled = true;
		if (hr.outcome == Outcome::Override) {
			r.overridden = true;
			r.value      = hr.value;
		} else if (hr.outcome == Outcome::Cancel) {
			r.cancelled = true;
			r.value     = hr.value;
			break;
		}
	}
	--depth_;
	return r;
}

DispatchResult EventBus::DispatchBefore(const EventArgs& args)
{
	return Run(args, true, 0);
}

DispatchResult EventBus::DispatchAfter(const EventArgs& args, int quest_value)
{
	return Run(args, false, quest_value);
}

int EventBus::Raise(const EventArgs& args, const std::function<int()>& quests)
{
	auto before = DispatchBefore(args);
	if (before.cancelled) {
		return before.value;
	}
	int value = quests ? quests() : 0;
	if (before.overridden) {
		value = before.value;
	}
	auto after = DispatchAfter(args, value);
	return after.value;
}

std::uint64_t EventBus::AddFormula(std::string_view name, FormulaHandler handler, int priority, std::string owner)
{
	if (!handler || !FormulaExists(name)) {
		return 0;
	}
	auto sub      = std::make_shared<FormulaSub>();
	sub->id       = next_id_++;
	sub->priority = priority;
	sub->order    = next_order_++;
	sub->owner    = std::move(owner);
	sub->handler  = std::move(handler);
	auto& list    = formulas_[std::string(name)];
	auto at = std::upper_bound(list.begin(), list.end(), sub, [](const auto& a, const auto& b) {
		return a->priority != b->priority ? a->priority > b->priority : a->order < b->order;
	});
	list.insert(at, sub);
	return sub->id;
}

bool EventBus::HasFormula(std::string_view name) const
{
	auto it = formulas_.find(std::string(name));
	return it != formulas_.end() && !it->second.empty();
}

std::optional<std::int64_t> EventBus::Formula(std::string_view name, FormulaArgs& args)
{
	auto it = formulas_.find(std::string(name));
	if (it == formulas_.end() || it->second.empty()) {
		return std::nullopt;
	}
	auto list = it->second;
	for (const auto& s : list) {
		if (!s->alive) {
			continue;
		}
		try {
			if (auto v = s->handler(args)) {
				return v;
			}
		} catch (const std::exception& ex) {
			if (error_sink_) {
				error_sink_(s->owner, ex.what());
			}
		}
	}
	return std::nullopt;
}

std::size_t EventBus::HandlerCount() const
{
	std::size_t n = 0;
	for (const auto& [slot, list] : subs_) {
		n += list.size();
	}
	return n;
}

std::size_t EventBus::FormulaHandlerCount() const
{
	std::size_t n = 0;
	for (const auto& [name, list] : formulas_) {
		n += list.size();
	}
	return n;
}

} // namespace hs
