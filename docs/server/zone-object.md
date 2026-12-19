# The zone object

**Goal (phase two, steps 2 to 5).** A zone's state lives in its `Zone` object instead of in process globals. That
lets one zone host process run several zones, and lets a zone's state be saved and moved. About 4,500 uses of four
globals stand in the way, all in zone/:

| Global | Uses at the start |
|---|---|
| `zone->` | 1,944 |
| `entity_list.` | 1,609 |
| `parse->` | 554 |
| `worldserver.` | 392 |

They are converted one system at a time, and each converted system goes through the zone object:

- `Zone::Entities()`, `Zone::Quests()` and `Zone::World()` give the zone's entity list, quest parser and world link.
  `Zone::GetEventBus()` and `Zone::GetAddonHost()` were per zone from the start.
- `Mob::CurrentZone()` is the zone a mob is in. Code in a mob's members writes `CurrentZone().Entities()...` and
  never names a global.

For now, `Entities()`, `Quests()` and `World()` return the process's single copies, and `CurrentZone()` returns the
running zone. In step 5 the members move into `Zone` and each mob keeps its own zone pointer. Converted code then
needs no further change. Only the code still on the globals has to be looked at again.

## Converted

| System | Files | Converted | Left on globals, and why |
|---|---|---|---|
| Event bus, formulas, hooks | event_bus, zone_formulas | per zone from the start | |
| Server add-ons | addon_host | one host per zone, owned by `Zone` | the `hs.*` functions use the running zone (no mob to ask) |
| Bots | bot.cpp, botspellsai.cpp, bot_raid.cpp | 115 | 20 in static and free functions, and the destructor (it also runs at process exit, after the zone is gone) |
| Mercenaries | merc.cpp | 55 | 21 in static and free functions |

**Rules for converting:**

- Inside a mob's member function, use `CurrentZone()`. Code that can run with no zone booted (destructors, process
  start and exit, world-only paths) stays on the globals until step 5 gives it a zone to ask. Mark such a line with a
  comment.
- A static or free function has no mob. It keeps the global, or takes a `Zone&` once its callers have one.
