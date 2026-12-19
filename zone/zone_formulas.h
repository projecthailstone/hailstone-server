#pragma once

// The game's formulas as override points (zone/event_bus.h "Formulas"): where C++ computes a value an add-on may
// replace, it asks the running zone's bus first. The default stays in C++: with no handler, or none that gives a
// value, nothing changes. A formula's handlers run before lua_mod's hooks of the same point.

#include "zone/event_bus.h"

#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string_view>
#include <utility>

struct DamageHitInfo;

namespace hs {

// The formula's value, nullopt to keep the default. `out`, when given, receives the inputs as the handler left them.
inline std::optional<std::int64_t> ZoneFormula(std::string_view name, Mob* self, Mob* other,
                                               std::initializer_list<std::pair<const char*, std::int64_t>> values,
                                               FormulaArgs* out = nullptr)
{
	auto* bus = ZoneEvents();
	if (!bus || !bus->HasFormula(name)) {
		return std::nullopt;
	}
	FormulaArgs a;
	a.self  = self;
	a.other = other;
	a.values.reserve(values.size());
	for (const auto& [k, v] : values) {
		a.values.emplace_back(k, v);
	}
	auto r = bus->Formula(name, a);
	if (out) {
		*out = std::move(a);
	}
	return r;
}

// A regen formula (regen.hp, regen.mana, regen.endurance): this tick's `amount`, or what a handler gives instead.
inline std::int64_t RegenFormula(std::string_view name, Mob* mob, std::int64_t amount)
{
	auto v = ZoneFormula(name, mob, nullptr, {{"amount", amount}});
	return v ? *v : amount;
}

// A hook (zone/event_bus.h HookEvent) raised on the running zone's bus: its handlers of priority >= 0. Nothing ran
// (an empty result) with no handler.
inline DispatchResult RaiseHook(int hook, Mob* self, Mob* other = nullptr, std::uint32_t extra_data = 0,
                                std::string_view data = {}, Bot* bot = nullptr)
{
	auto* bus = ZoneEvents();
	if (!bus || !bus->Has(EventSource::Hook, hook)) {
		return {};
	}
	EventArgs a;
	a.source     = EventSource::Hook;
	a.event      = hook;
	a.mob        = self;
	a.bot        = bot;
	a.init       = other;
	a.extra_data = extra_data;
	a.data       = data;
	return bus->DispatchBefore(a);
}

// A formula about a melee hit: its fields are inputs, and the handler's changes to them are written back
// (zone/attack.cpp).
std::optional<std::int64_t> HitFormula(std::string_view name, Mob* self, Mob* other, DamageHitInfo& hit);

} // namespace hs
