#pragma once

// The zone's event bus (docs/server/event-bus.md). Every quest event the zone raises, and the hooks and formulas
// below, pass through it before (and, for handlers of negative priority, after) the zone's quest scripts. A handler
// subscribes to one typed event by name, with a priority and a filter, and may let the event go on, override the
// value it returns to the C++ that raised it (the value C++ reads as "ignore the default"), or cancel it: no handler
// after it and no quest script runs, and its value is returned.
//
// Event names are <source>.<event>: the source is what raised it (npc, player, item, spell, encounter, bot, merc,
// zone), the event a QuestEventID without EVENT_ in lower case (npc.say, player.enter_zone, item.click). Hooks are
// events with no quest counterpart (bot.ai_tick, bot.choose_target, addon.message): HookEvent below.
//
// Formulas are named override points of the game's math (combat.hit_chance, xp.for_kill, loot.drop_chance,
// regen.hp, spell.effect_value): the default stays in C++, and the first handler, by priority, that returns a value
// replaces it. A formula's inputs are named integers the handler may also change (a hit's damage).
//
// One bus per zone. Nothing here knows the zone's globals: what raised an event fills EventArgs, so the bus links
// into the unit tests alone.

#include "zone/event_codes.h"

#include <any>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

class Bot;
class Client;
class Merc;
class Mob;
class NPC;
class Zone;
namespace EQ { class ItemInstance; }

namespace hs {

enum class EventSource : std::uint8_t { NPC, Player, Item, Spell, Encounter, Bot, Merc, Zone, Hook, Count };

// Events with no quest counterpart, numbered after the quest events'. Their names have their own source.
enum HookEvent : int {
	HOOK_BOT_AI_TICK = _LargestEventID, // bot.ai_tick: cancel skips the bot's own AI this tick
	HOOK_BOT_CHOOSE_TARGET,              // bot.choose_target: override with an entity id to make it the target
	HOOK_BOT_CHOOSE_SPELL,               // bot.choose_spell: override with a spell id to cast it (extra_data: target)
	HOOK_BOT_GROUP_JOIN,                 // bot.group_join: cancel keeps it out
	HOOK_BOT_GROUP_LEAVE,                // bot.group_leave
	HOOK_BOT_SPAWN,                      // bot.spawn: cancel keeps it unspawned
	HOOK_BOT_STORE,                      // bot.store: its data is being saved (camp, zone, save)
	HOOK_COMBAT_DAMAGE,                  // combat.damage: before damage lands; override with the amount, cancel: none
	HOOK_ADDON_MESSAGE,                  // addon.message: a client's add-on message (data: add-on, then payload)
	HOOK_ADDON_CROSS_ZONE,               // addon.cross_zone: another zone's add-on message
	HOOK_ZONE_BOOT,                      // zone.boot: the zone has booted
	HOOK_ZONE_SHUTDOWN,                  // zone.shutdown: the zone is shutting down
	HOOK_PLAYER_RESUME,                  // player.resume: a client resumed without a zone-in (client-resume.md 7.4;
	                                     // self: the player, extra_data: the kind 1 move 2 failover 3 reconnect 4 fresh,
	                                     // data: its name). Raised in place of player.enter_zone and player.connect
	HOOK_ZONE_RESUMED,                   // zone.resumed: the zone runs again after a crash takeover (zone-state.md 9.4
	                                     // step 5; data "takeover", extra_data: the players held for a resume)
	_LargestHookEvent
};
inline constexpr int kEventCount = _LargestHookEvent;

extern const char* const kQuestEventNames[_LargestEventID]; // zone/event_names.cpp

// The name of `source` ("npc"), and of an event of it ("npc.say"); "" for a quest event of a hook's source.
std::string_view SourceName(EventSource source);
std::string EventName(EventSource source, int event);
// The source and event of a name, nullopt when it names none. A quest event exists for every source (whether the
// zone ever raises npc.enter_zone or not); a hook only for its own.
std::optional<std::pair<EventSource, int>> ParseEventName(std::string_view name);
// Every event's name, quest events for each source then the hooks: for documentation and #addon events.
std::vector<std::string> AllEventNames();

// What raised the event. Only the pointers for its source are set; the keys are what filters match.
struct EventArgs {
	EventSource source = EventSource::Zone;
	int event = 0;
	NPC* npc = nullptr;
	Client* client = nullptr;
	Bot* bot = nullptr;
	Merc* merc = nullptr;
	Mob* mob = nullptr;      // an event's self as a Mob (spell's caster, hook's bot ...)
	Mob* init = nullptr;     // the other party (who spoke, the attacker)
	EQ::ItemInstance* item = nullptr;
	Zone* zone = nullptr;
	std::string_view encounter;
	std::string_view data;
	std::uint32_t extra_data = 0;
	std::vector<std::any>* extra_pointers = nullptr;
	// Filter keys: 0 is none.
	std::uint32_t npc_id = 0;  // the npc's type id
	std::uint32_t item_id = 0;
	std::int32_t spell_id = 0;
};

// What a handler did.
enum class Outcome : std::uint8_t { Continue, Override, Cancel };
struct HandlerResult {
	Outcome outcome = Outcome::Continue;
	int value = 0;
	static HandlerResult Go() { return {}; }
	static HandlerResult Override(int v) { return {Outcome::Override, v}; }
	static HandlerResult Cancel(int v = 0) { return {Outcome::Cancel, v}; }
};

// 0 matches any. zone_id is checked against the bus's zone.
struct EventFilter {
	std::uint32_t npc_id = 0;
	std::uint32_t zone_id = 0;
	std::uint32_t item_id = 0;
	std::int32_t spell_id = 0;
};

using EventHandler = std::function<HandlerResult(const EventArgs&)>;

// A formula's inputs (and outputs): named integers, and the mobs it is about.
struct FormulaArgs {
	Mob* self = nullptr;
	Mob* other = nullptr;
	std::vector<std::pair<std::string, std::int64_t>> values;
	std::int64_t Get(std::string_view name, std::int64_t fallback = 0) const;
	void Set(std::string_view name, std::int64_t value);
};
using FormulaHandler = std::function<std::optional<std::int64_t>(FormulaArgs&)>;

// The formulas C++ offers; a handler for another name is refused.
extern const char* const kFormulaNames[];
extern const std::size_t kFormulaCount;
bool FormulaExists(std::string_view name);

struct DispatchResult {
	bool handled = false;   // some handler ran
	bool cancelled = false; // a handler cancelled: skip the quests and return value
	bool overridden = false;
	int value = 0;
};

class EventBus {
public:
	explicit EventBus(std::uint32_t zone_id = 0) : zone_id_(zone_id) {}

	void SetZoneId(std::uint32_t zone_id) { zone_id_ = zone_id; }
	std::uint32_t ZoneId() const { return zone_id_; }

	// A handler of `owner` (an add-on's name, "" C++'s own) for the named event; 0 when the name is no event.
	// Higher priorities run first; priority below 0 runs after the zone's quest scripts. Equal priorities run in
	// the order they subscribed.
	std::uint64_t Subscribe(std::string_view name, EventHandler handler, int priority = 0, EventFilter filter = {},
	                        std::string owner = {});
	std::uint64_t Subscribe(EventSource source, int event, EventHandler handler, int priority = 0,
	                        EventFilter filter = {}, std::string owner = {});
	bool Unsubscribe(std::uint64_t id);
	// Every handler and formula of `owner`; how many.
	std::size_t UnsubscribeOwner(std::string_view owner);

	// Whether a handler could run for the event with these keys: the zone asks before it builds an event's data.
	bool Has(EventSource source, int event) const;
	bool Has(EventSource source, int event, std::uint32_t npc_id, std::uint32_t item_id, std::int32_t spell_id) const;

	// The handlers of priority >= 0, in order. A cancel stops them.
	DispatchResult DispatchBefore(const EventArgs& args);
	// The handlers of priority < 0, after the quests (whose value is `quest_value`): an override replaces it.
	DispatchResult DispatchAfter(const EventArgs& args, int quest_value);
	// Both, around `quests` (the zone's scripts), as the zone raises an event: returns the event's value.
	int Raise(const EventArgs& args, const std::function<int()>& quests);

	std::uint64_t AddFormula(std::string_view name, FormulaHandler handler, int priority = 0, std::string owner = {});
	bool HasFormula(std::string_view name) const;
	std::optional<std::int64_t> Formula(std::string_view name, FormulaArgs& args);

	std::size_t HandlerCount() const;
	std::size_t FormulaHandlerCount() const;

	// A handler that throws is caught here: reported to this (the owner, what) and treated as Continue.
	using ErrorSink = std::function<void(const std::string& owner, const std::string& what)>;
	void SetErrorSink(ErrorSink sink) { error_sink_ = std::move(sink); }

private:
	struct Sub {
		std::uint64_t id;
		int priority;
		std::uint64_t order;
		EventFilter filter;
		std::string owner;
		EventHandler handler;
		bool alive = true;
	};
	struct FormulaSub {
		std::uint64_t id;
		int priority;
		std::uint64_t order;
		std::string owner;
		FormulaHandler handler;
		bool alive = true;
	};

	static std::size_t Slot(EventSource source, int event);
	bool Matches(const EventFilter& f, std::uint32_t npc_id, std::uint32_t item_id, std::int32_t spell_id) const;
	DispatchResult Run(const EventArgs& args, bool before, int value);

	std::uint32_t zone_id_;
	std::uint64_t next_id_ = 1;
	std::uint64_t next_order_ = 1;
	std::unordered_map<std::size_t, std::vector<std::shared_ptr<Sub>>> subs_; // sorted: priority down, then order
	std::unordered_map<std::string, std::vector<std::shared_ptr<FormulaSub>>> formulas_;
	ErrorSink error_sink_;
	int depth_ = 0;
};

// The running zone's bus, or null before it boots (zone/zone.cpp).
EventBus* ZoneEvents();

} // namespace hs
