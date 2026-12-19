# The zone event bus

Every zone has one event bus (`zone/event_bus.h`, `Zone::GetEventBus()`). Quest events, hooks and formulas all pass
through it. C++ add-ons and server add-ons (docs/server/addons.md) subscribe to it. The zone's Lua quest scripts
still run as before: the bus sits in front of them.

## Events

An event's name is `<source>.<event>`.

- **source** is what raised it: `npc`, `player`, `item`, `spell`, `encounter`, `bot`, `merc` or `zone`.
- **event** is the quest event without `EVENT_`, in lower case (`zone/event_codes.h`, names in
  `zone/event_names.cpp`).

Examples: `npc.say`, `npc.death_complete`, `player.enter_zone`, `item.item_click`, `spell.spell_effect_client`,
`bot.cast`, `zone.timer`. That gives about 150 typed events, one for each quest event.

**Hooks** are events that have no quest counterpart. Their numbers come after the quest events' numbers.

| Hook | Raised | Cancel | Override |
|---|---|---|---|
| `bot.ai_tick` | at the start of each bot AI pass (self: the bot, other: its owner) | skips this pass | |
| `bot.choose_target` | after the bot picks a target (extra_data: its entity id) | | the target, as an entity id (0: none) |
| `bot.choose_spell` | before the bot's AI casts (other: the target, extra_data: the spell type) | no cast | casts that spell id |
| `bot.group_join` | before a bot joins a group (other: the leader) | keeps it out | |
| `bot.group_leave` | when a bot leaves a group | | |
| `bot.spawn` | before a bot spawns (extra_data: the bot id) | no spawn | |
| `bot.store` | when a bot is saved | | |
| `combat.damage` | at the start of `Mob::CommonDamage` (other: the attacker, extra_data: the damage) | no damage | the damage dealt |
| `addon.message` / `addon.cross_zone` | reserved for add-on traffic | | |
| `zone.boot` / `zone.shutdown` | when the zone has booted, and before it shuts down | | |
| `player.resume` | a client resumed without a zone-in (client-resume.md 7.4): raised once per resume in place of `player.enter_zone` and `player.connect`, which do not fire (self: the player, extra_data: the kind, 1 move, 2 failover, 3 reconnect, 4 fresh; data: the kind's name). C5-4b raises kind 3 | | |
| `zone.resumed` | the zone runs again on its old backup after a crash takeover (zone-state.md 9.4 step 5; S5-20): raised once, after the load, the effects and the epoch (data: "takeover"; extra_data: the players held for a resume) | | |

## Handlers

`Subscribe(name, handler, priority, filter, owner)` returns an id. `Unsubscribe(id)` removes one handler, and
`UnsubscribeOwner(owner)` removes all of an owner's handlers.

- **Priority.** Handlers with priority 0 or more run *before* the quest scripts, highest first. Handlers with a
  negative priority run *after* the quest scripts, and see the value the scripts returned. Equal priorities run in the
  order they subscribed.
- **Filter.** `npc_id` (an NPC type id), `zone_id`, `item_id` and `spell_id` are each 0 for "any". A handler with a
  filter runs only for events that carry that key.
- **Result.** `Go()` lets the event continue. `Override(v)` makes `v` the value returned to the C++ that raised the
  event, after the quest scripts still run. `Cancel(v)` stops the event: no later handler and no quest script runs,
  and `v` is returned.
- A handler that throws is reported to the bus's error sink and skipped.
- Nesting is bounded: an event raised from inside a handler more than 32 levels deep is dropped.
- Handlers removed during a dispatch don't run, and handlers added during a dispatch wait for the next one.

`QuestParserCollection` raises every quest event through the bus (`EventNPC` → `bus->Raise(args, scripts)`).
`HasQuestSub` and the other `Has*QuestSub` functions also return true when a bus handler is listening, so C++ that
checks before building an event still raises it.

## Formulas

A formula is a named override point in the game's math. The default stays in C++. The first handler, by priority,
that returns a value replaces the default. The inputs are named integers, which a handler can also change. All
formula points sit just before the old `lua_mod` hooks, which still run when no handler answers.

| Formula | Where | Inputs |
|---|---|---|
| `combat.hit_chance`, `combat.avoid_damage`, `combat.mitigation`, `combat.critical`, `combat.damage_table`, `combat.outgoing_hit` | attack.cpp, tune.cpp | the hit: `base_damage`, `min_damage`, `damage_done`, `offense`, `tohit`, `hand`, `skill` (the handler's changes are written back) |
| `combat.damage_amount` | `Mob::CommonDamage` | `damage`, `spell_id`, `skill`, `avoidable`, `buff_slot`, `buff_tic`, `special` |
| `combat.heal` | `Mob::HealDamage` | `amount`, `spell_id` |
| `xp.for_kill` | exp.cpp | `level` (the victim's) |
| `xp.for_level`, `xp.aa_required` | exp.cpp | `level` |
| `xp.set`, `xp.set_aa` | `Client::SetEXP` | `source`, `current`, `set`, `rezz` |
| `loot.drop_chance` | `NPC::LootChance`, for each loot table entry | `kind`, `lootdrop_id`, `item_id`, `chance` (percent × 100) |
| `regen.hp`, `regen.mana`, `regen.endurance` | clients, bots, mercs, NPCs | `amount` |
| `spell.effect_value` | `Mob::CalcSpellEffectValue_formula` | `formula`, `base_value`, `max_value`, `caster_level`, `spell_id`, `tics_remaining` |
| `spell.immune` | `Mob::IsImmuneToSpell` | `spell_id` (non-zero: immune) |
| `faction.personal` | client faction hits | `value`, `faction_id`, `current`, `temp`, `min`, `max` |

From C++, call `hs::ZoneFormula(name, self, other, {{k, v}...})` (`zone/zone_formulas.h`). It returns nullopt when no
handler answered. `hs::RegenFormula` and `hs::RaiseHook` are shorthands. A formula name that isn't in
`kFormulaNames` is refused.

## Tests

`tests/event_bus_test.h` covers priorities, before/after dispatch, cancelling, overriding, filters, removal during a
dispatch, owners, the depth guard, formulas and names.
