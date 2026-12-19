# Server add-ons

A server add-on is a folder of Lua that a zone loads from `addons/<name>/` in the server's folder. That is the server
path's `addons` folder, beside `quests`. Each zone runs its own copy in its own sandboxed Lua 5.5 state. Add-ons hook
the zone's event bus (docs/server/event-bus.md), add `#commands`, keep tables of their own, and can talk to client
scripts and to their copies in other zones.

The code: `zone/addon_host.{h,cpp}` (host and `hs.*` API), `zone/addon_sandbox.{h,cpp}` (the Lua state and its
limits), `zone/addon_sql.{h,cpp}` (the SQL guard), and `common/hailstone/addon_manifest.{h,cpp}` (manifest, signing,
load order). The live test lives in `utils/addons/smoke/` (see "Testing").

## The manifest: `hailstone-addon.txt`

Each line is one record: a word, then its values. Blank lines and `#` comments are ignored.

| Record | Meaning |
|---|---|
| `hailstone-addon 1` | the first line: the format's version |
| `name <name>` | 1 to 32 letters, digits, `-` and `_`, starting with a letter or digit; it must match the folder's name |
| `kind server` | a server add-on (the client's kinds are refused) |
| `version <a.b.c>` | its version |
| `api <n>` | the `hs` API version it was written for; the host refuses a newer one (this host: 1) |
| `min_server <a.b.c>` | optional: the oldest add-on host it runs on (this host: 1.0.0) |
| `main <file.lua>` | optional: the file to run (default `main.lua`) |
| `author`, `description` | free text |
| `caps <cap,cap,...>` | the capabilities it asks for (below) |
| `requires <name> [min version]` | an add-on it can't run without, loaded first |
| `wants <name> [min version]` | an add-on loaded first when present |
| `setting <name> <int\|number\|bool\|string> <default> [description]` | a setting the server's admins can change |
| `key <hex>` and `signature <hex>` | an Ed25519 public key, and a signature over the file's bytes before the signature line |

Signing uses the same format as the client's add-ons (hailstone-client `tools/hailstone_sign`). With the rule
`Addons:RequireSignedAddons` on, an unsigned add-on is refused. `Addons:AddonTrustedKeys` is a comma-separated list of
public keys in hex: when it is set, only those keys are accepted.

**Load order.** `requires` and `wants` put each add-on after the ones it names (Kahn's algorithm, ties by name).
An add-on is refused when something it `requires` is missing, too old or in a cycle, and so is every add-on that
requires it. A cycle made only of `wants` is broken.

## Capabilities

| Cap | Allows |
|---|---|
| `read` | snapshot tables of mobs, the zone and items (`hs.world`, `hs.items.info`, snapshots in events) |
| `events` | `hs.on`, and `hs.formula` together with `act` |
| `act` | the quest objects (luabind, as in quests) in events and from `hs.mob`; `hs.formula` |
| `db` | `hs.db.query` on the add-on's own tables, and its migrations |
| `items` | `hs.items.give` |
| `commands` | `hs.command` |
| `net` | `hs.net`: messages to and from client scripts |
| `cross_zone` | `hs.cross_zone`: messages to its copies in other zones |
| `admin` | `hs.admin`: reload, disable, enable and status of add-ons |

An add-on gets the caps it asks for, minus the rule `Addons:AddonDeniedCaps` (a comma-separated list). A row in
`hailstone_addon_policy` (`addon`, `enabled`, `caps`, `notes`) can turn the add-on off (`enabled = 0`) or narrow its
caps to a list. Calling a function without its cap raises an error that names the cap.

## The sandbox

- Only these libraries are loaded: base, `coroutine`, `math`, `string`, `table` and `utf8`. There is no `io`, `os`,
  `debug` or `package`. `dofile`, `loadfile` and `string.dump` are removed. `load` accepts text only.
  `collectgarbage` allows only `collect`, `count`, `step` and `isrunning`. `print` goes to the zone log.
- `require("mod.name")` loads `mod/name.lua` from inside the add-on's folder only. Paths that resolve outside it
  (through `..` or a symlink) are refused, and so are require cycles.
- **Time.** Each call into the add-on (an event, a command, a timer, `on_load`) has `Addons:AddonCallBudgetMS`
  (50 ms by default). A runaway call is stopped, and so is a runaway pattern match inside `string.*`, and the add-on
  is disabled.
- **Memory.** Each add-on's Lua state is capped at `Addons:AddonMemoryLimitMB` (64). Running out disables it.
- **Errors.** An error in a handler is logged (`#addon errors`) and that event continues. After
  `Addons:AddonMaxErrors` errors (25), the add-on is disabled. A disabled add-on keeps its `hs.state` for
  `#addon enable`.

## Lifecycle

- `on_load()` runs after the main file, when the zone boots or the add-on is enabled.
- `on_unload()` runs before the zone shuts down.
- `on_reload(old_state)` runs instead of `on_load` after `#addon reload` or `#addon enable`.
- `on_setting(name, value)` runs when an admin changes a setting.

**Reload is all or nothing.** The new version is built in a fresh state, from its manifest and migrations to the end
of its main file and `on_reload`. Only then does it replace the old version, taking over `hs.state` and the running
timers by name. If any step fails, the old version keeps running and the error is reported.

**`hs.state`** is a table of plain data: nil, booleans, numbers, strings, and tables of those. Functions, userdata,
metatables and shared or cyclic tables are refused. The host saves it in `hailstone_addon_state` for each zone and
zone version:

- at shutdown, after `on_unload`;
- when the add-on is disabled;
- on `hs.save_state()`.

It is loaded again before the main file runs when the zone next boots. Dynamic instances don't save their state.

A zone state save (zone-state.md 16.11) also carries each add-on's `hs.state` and its running timers. A load
reloads an add-on whose saved record differs from what runs, as `#addon reload` does: `on_reload` gets the saved
state, and the timers keep the time they had left.

## Database

- Tables are named `addon_<name>_<table>`. In SQL, write `{t}` for the prefix: `CREATE TABLE {t}visits (...)`
  creates `addon_<name>_visits`.
- **Migrations** are `migrations/*.sql` in the add-on's folder, applied once each in name order. They are recorded in
  `hailstone_addon_migrations`.
- `hs.db.query(sql, ...)` binds `?` to its arguments. A statement that returns rows gives an array of
  `{column = text}`. Any other statement gives `{affected = n, insert_id = n}`.
- **The SQL guard** applies to every statement, migrations included:
  - only one statement, with no comments, no `@` variables, and no `GRANT`, `LOAD`, `OUTFILE`, `SHUTDOWN` or
    similar;
  - every table it names (FROM, JOIN, INTO, UPDATE, TABLE, ON for indexes, REFERENCES) must carry the add-on's prefix;
  - `db.table` qualification is refused.
- Settings are stored in `hailstone_addon_settings`.

## The `hs` API (version 1)

| Function | Cap | What |
|---|---|---|
| `hs.name`, `hs.version`, `hs.api`, `hs.host_version` | | |
| `hs.log(...)` | | a line in the zone log |
| `hs.has(cap)` | | whether the add-on holds a cap |
| `hs.time()`, `hs.now()` | | the zone's clock in ms; Unix time in seconds |
| `hs.on(event, fn [, {priority, npc_id, zone_id, item_id, spell_id}])` | events | `fn(e)` for each event. `e` has `event`, `data`, `extra_data`, `npc_id`, `item_id`, `spell_id`, `self` and `other`, plus the quest arguments with `act`. Return `hs.CANCEL [, v]`, `hs.OVERRIDE [, v]` or a number (override), or nothing to continue. Returns an id |
| `hs.off(id)` | events | removes a handler |
| `hs.formula(name, fn [, {priority}])` | events, act | `fn(t)`: `t` holds the inputs, `self` and `other`. Return a number to replace the default. Inputs changed in `t` are written back |
| `hs.timer.start(name, ms [, {repeat, data}])`, `hs.timer.stop(name)`, `hs.timer.active(name)` | | timers. `hs.on_timer(name, fn)` gets `fn(data, name)` |
| `hs.command(name, fn [, {level, help}])` | commands | `#name args`: `fn(player, args, reply)`, where `reply(text)` answers the player. `level` is the minimum admin status (default 0) |
| `hs.export(name, fn)`, `hs.call(addon, name, ...)` | | functions other add-ons can call. Arguments and results are plain data, copied between the two states |
| `hs.mob(id)` | act | the quest object for an entity id |
| `hs.settings.get(name)`, `hs.settings.all()` | | the add-on's settings |
| `hs.db.query(sql, ...)` | db | see Database |
| `hs.world.zone()`, `hs.world.players()`, `hs.world.entity(id)` | read | snapshots |
| `hs.items.info(id)` | read | an item's main fields |
| `hs.items.give(player, item_id [, charges])` | items | |
| `hs.net.send(player, payload)`, `hs.net.on_message(fn)` | net | messages to and from client scripts. `fn(player, payload)` |
| `hs.cross_zone.send(zone, payload)`, `hs.cross_zone.on_message(fn)` | cross_zone | to the same add-on in the zone with that short name, or `"*"` for every other zone, through world. `fn(from_zone, payload)` |
| `hs.admin.reload(name)`, `.disable(name [, why])`, `.enable(name)`, `.status()` | admin | |
| `hs.state` | | the saved table (see Lifecycle). `hs.save_state()` saves it now |

Payloads are at most 8192 bytes, and can be any bytes.

## Client messages: OP_HailstoneAddonMessage (0x143e)

Messages go both ways between a zone's add-on and the client, with the same layout in each direction:

- `u8` name length (1–32);
- the add-on's name;
- `u16` payload length, little-endian, at most 8192;
- the payload.

A packet whose lengths don't match is dropped.

- **In the client:** `hailstone.server_message(addon, payload)` and `hailstone.on_server_message(addon, fn)`, with the
  `net` permission (hailstone-client docs/scripting-reference.md).
- **Across zones:** messages travel through world as `ServerOP_HailstoneAddon` (0x47A1).
- **On a stock EQEmu zone,** the opcode is unknown and dropped.

## Admin: `#addon`

`#addon list | reload <name> | enable <name> | disable <name> | errors [name] | set <name> <setting> <value> |
commands | events`. It needs GM lead admin status. A `#command` that the zone doesn't know is offered to the add-ons'
commands.

## Rules (category Addons)

| Rule | Default | Meaning |
|---|---|---|
| `AddonsEnabled` | true | load add-ons at all |
| `RequireSignedAddons` | false | refuse unsigned add-ons |
| `AddonTrustedKeys` | "" | accept only these keys (hex, comma separated) |
| `AddonDeniedCaps` | "" | caps no add-on gets |
| `AddonMemoryLimitMB` | 64 | per add-on |
| `AddonCallBudgetMS` | 50 | per call |
| `AddonMaxErrors` | 25 | errors before an add-on is disabled |

## Testing

- `tests/addon_test.h` covers the manifest, refusals, signatures, the load plan, the sandbox's libraries,
  `require`, the time and memory limits, serialization and the SQL guard.
- `utils/addons/smoke/` holds four add-ons and `addons.quest`. Copy the add-ons into the server's `addons/` folder.
  Then play the quest with hailstone-client's `tools/live_smoke.sh` (playprobe) as a GM character. It checks:
  - events, cancelling, commands, settings, migrations and the database;
  - reload with state handover, and a failed reload that keeps the old version;
  - exports, timers and the sandbox;
  - a runaway add-on being disabled;
  - the client message round trip and the cross-zone relay.
