# Quests in the content database

All quest and event scripts live in the content database, in the table `quest_scripts`. That covers NPC, player, item, spell, zone, bot, merc and encounter scripts, `script_init`, `lua_modules` (with the converted plugins) and the Lua mods. The zones read scripts from that table, not from the quests folder. The folder stays as the git repository the table is exported to and imported from.

## The table

| column | |
|---|---|
| `path` | The script's path below the quests root, as in the git repository. Examples: `qeynos2/Guard_Bob.lua`, `global/global_player.lua`, `lua_modules/items.lua`, `lua_modules/plugin.lua`, `mods/load_order.txt`. Case-sensitive. |
| `body` | The file's bytes. |
| `checksum` | The MD5 of `body` in lower-case hex. In SQL this is `MD5(body)`. |
| `updated_at`, `updated_by` | When the row last changed, and who changed it (`import`, or a tool's name). |

The zones go on building the paths they always have, such as `quests/qeynos2/v0/10.lua` and `lua_modules/items.lua`, and find files with the same lookup order. The store (`common/database/script_store.h`) maps each path to its key through the configured quest, `lua_modules`, plugins and mods folders.

What each kind of script goes through:
- Lua scripts are compiled from the database: `luaL_loadbuffer`, with the file's path as the chunk name, so errors still name the file.
- `require` looks in `lua_modules/` in the table first. Libraries installed on disk (luarocks folders, C modules) are still found after that.

## When the store is on

The store is on when `quest_scripts` has rows. An empty table means quests load from disk, as before, so nothing changes until the first import.

If the table check or index read fails during a reload, the host keeps its last enabled index
for that database connection. It still needs database access to read script bodies. On first
load or when changing connections, the same failure falls back to disk. A successful reload
of an empty table still selects disk.

`hailstorm.json` can keep quests on disk while the table has rows, for example while working on scripts locally:

```json
{ "quests": { "source": "files" } }
```

The zone log reports which source it uses: `Quests load from the content database ([7973] scripts)`.

## Changing a script

1. Change the row in `quest_scripts` (management tools do this). Set `checksum = MD5(body)`.
2. Run `#reloadquests` (or `#rq`) in game, or `reloadquests` on the world console. A reload re-reads the table's index, so new, changed and deleted scripts all take effect.

## Git: export and import

```sh
# table -> folder (default: the configured quests folder); --commit commits when the folder is a git repository
./bin/world quests:export [folder] [--commit] [--message="text"]

# folder -> table; the table ends up matching the folder exactly
./bin/world quests:import [folder] [--expect=folder]
```

- **Export** writes every row and deletes files the table does not have. It never touches hidden files and folders (`.git`, `.gitignore`). If the server has no git identity, it commits as "Hailstone Server".
- **Import** adds new files, updates changed ones, and deletes rows for files that are gone, all in one transaction. Unchanged files keep their `updated_at`. Hidden files are skipped.
- An import that fails (a missing folder, an unreadable file, a path longer than 255 characters) changes nothing.
- `--expect=FOLDER` imports only if `quest_scripts` and the drafts still hold exactly that folder, checked in the import's transaction under the publish lock (`hs_content_publish`, which every publish takes), so nothing published since can be overwritten. A difference refuses the import and names the differing files (quest-data.md 11.7 uses it for Q8's batches).
- Every draft the import writes or deletes gets a `quest_data.import` row in `hs_audit_log` (before and after canonical JSON, who: `quests:import ($USER)`), and the import one `quests.import` row with its counts, in the import's transaction. An import that cannot write them changes nothing.
- **Quest data** ([quest-data.md](quest-data.md)): the folder's `quest_data/` holds the quest data drafts, one
  `quest_data/<name>.json` per quest, in canonical JSON. They are not scripts: import writes them to the draft tables
  (`hs_quest` and its five child tables) in the same transaction as the scripts, and export writes the drafts back,
  deleting the files of removed quests. Import reads and checks every file before it touches the database, so one bad
  document (not valid JSON, a structure error, a file whose `name` is not its path, anything else in `quest_data/`)
  changes nothing, scripts included. Import holds the `hs_content_publish` lock while it writes, in one strict
  transaction: a lost connection fails the import instead of committing part of it. Export reads scripts and drafts
  in one consistent snapshot. Both use the content database's connection (`content_db`), as the zones do. A draft is not seen
  by players until it is published (quest-data.md section 5).

To rebuild the database's scripts from git, check the commit out and import it.

hs-control commits to the same repository after every publish holding scripts (management.md "Git export and
history", slice M4c), and `hs-control quests:git-init` makes the folder a repository when it is not one. hs-control
only writes a repository it made, or one it was told to adopt with `hs-control quests:git-init --adopt` (a clone of a
quests repository, say): both set `hailstorm.quests = true` in the repository's own git config. Any other repository in
the folder is left alone (its history is still read). Export (both
world's and hs-control's) takes the MariaDB lock `hs_quests_git`, so the two never write the folder at once. The
content export (`content:export`, content-registry.md section 12) is a separate repository beside this one, never
inside it: an export here deletes files the table does not have.

## First import on an existing server

```sh
./bin/world quests:import      # loads the quests folder
# restart the zones, or #reloadquests in each
```

On the test server, the first import loaded 7,973 files (43 MB). An export into an empty folder then matched the original byte for byte.

## Tests

- **Unit:** `tests/script_store_test.h` covers path-to-key mapping, the store against the disk, which keys may be exported, and checksums.
- **Unit:** `tests/quest_data_store_test.h` covers the canonical JSON, the document-to-rows mapping, and reading and writing `quest_data/` in a folder.
- **Live:** `utils/quests/smoke/quest_data_import.sh` (below in quest-data.md, slice 1) runs export, import and a refused import against a server.
- **Live:** `utils/quests/smoke/store_v1.quest` and `store_v2.quest` check that scripts which exist only in the table run, that `require` finds a stored module, that the converted plugins load from it, and that an edit shows after `#rq`. Write the probe scripts with `utils/quests/smoke/probe.py v1 | mariadb <content db>`, run `store_v1`, then repeat with `v2` and `store_v2`. Remove them with `probe.py remove`.

## Lua 5.1 → 5.5 check of the existing quests

The quests were written for LuaJIT (Lua 5.1); the server runs Lua 5.5. These are the results for the test server's 4,207 `.lua` files (3,753 quests and 478 `lua_modules`, December 2026).

- **Syntax:** every file compiles under 5.5. New reserved words (`goto`, `global`) are not used as names.
- **Number text:** floats with integer values print without `.0`, so `10/2` reads `5` in NPC text, and fractions passed where an integer is wanted are cut toward zero (`libs/lua/hailstone-server.patch`, luabind's converters).
- **Removed functions:** `unpack`, `loadstring`, `table.getn`, `table.maxn`, `math.mod`, `math.pow`, `math.ldexp`, `string.gfind` and the `bit` library are provided (`zone/lua_compat.cpp`). Nothing uses `setfenv`, `getfenv`, `module()`, `table.foreach`, `table.setn`, `math.log10`, `math.atan2`, `math.frexp` or the 5.0 `arg` table.
- **Changed behaviour:**
  - `table.remove` and `table.insert` raise "position out of bounds" since 5.3, where 5.1 did nothing or stored the value. `pojustice/#Event_Hanging_Control.lua` removes entity IDs from a table keyed by ID and would fail on every signal. The compat layer restores 5.1's handling for every script.
  - No `string.gsub` replacement uses a stray `%` (an error since 5.2).
  - Five modules use metatables. None defines `__le` through `__lt`, the fallback 5.4 removed.

`tests/lua_runtime_test.h` covers each of these.

## The quest format

A quest file says what it attaches to and lists its handlers:

```lua
quest.npc({zone = "qeynos2", file = "Guard_Bob"}, {
	say = function(e) ... end,
	trade = function(e) ... end,
})
```

`quest.npc`, `quest.global_npc`, `quest.player`, `quest.global_player`, `quest.item`, `quest.spell`, `quest.encounter`, `quest.zone`, `quest.global_zone`, `quest.bot`, `quest.global_bot`, `quest.merc` and `quest.global_merc` register the handlers as the script's `event_<name>` functions (`zone/lua_quest_api_extra.cpp`).

### Where a quest attaches

The header, not the file's path, says what a quest belongs to, so renaming or moving a script changes nothing. When the store loads, it reads each script's header: the first line that starts with `quest.<kind>(` and has a literal target. It then indexes the script under the place the zone looks for it:

| Header | Attaches as |
|---|---|
| `quest.npc(1234, ...)` | NPC type 1234, in any zone (`global/1234`) |
| `quest.npc({zone = "qeynos2", id = 10}, ...)` | NPC type 10 in Qeynos (`qeynos2/10`) |
| `quest.npc({zone = "qeynos2", name = "Guard Bob"}, ...)` or `file = "Guard_Bob"` | that NPC name in the zone (`qeynos2/Guard_Bob`) |
| `quest.npc({zone = "droga", version = 1, file = "x"}, ...)` | instance version 1 only (`droga/v1/x`) |
| `quest.npc({zone = "qeynos2", default = true}, ...)` | every NPC in the zone without its own quest |
| `quest.player({zone = "droga"}, ...)`, `quest.zone`, `quest.bot`, `quest.merc` | that zone (`droga/player`); without a zone, every zone |
| `quest.global_npc({}, ...)` and the other `global_` kinds | the global script (`global/global_npc`) |
| `quest.item({file = "CHRMIntGain"}, ...)` | item script `CHRMIntGain` (`global/items/CHRMIntGain`) |
| `quest.spell(2522, ...)` | spell 2522 (`global/spells/2522`) |
| `quest.encounter({zone = "pod", name = "boss"}, ...)` | that encounter |

The zone's lookup order is unchanged: by ID, then by name, then the default, first in the instance version, then in the zone, then global.

- A script without a header (`function event_say(e) ... end`) attaches by its path, as before. So do modules (`lua_modules/`) and mods.
- If two headers name the same place, the script whose path sorts first is used, and the zone logs a warning. A script whose path a header has taken is not used, and the zone logs that too.
- A header whose target is computed (`quest.npc({zone = z}, ...)`) or would leave its folder attaches nothing by its header; the script attaches by its path.

The store keeps each script's target in `quest_scripts.attach`, alongside the checksum it was read from (`attach_sum`), and which event handlers the script has in `quest_scripts.handlers` (1 trade, 2 say; the Find window's quest NPCs, [hailstone-native.md](hailstone-native.md) section 3). Zones read only the scripts that changed since then, or whose `handlers` is NULL, and `quests:import` fills all three columns as it writes. Tools that write `quest_scripts` directly don't need to touch them: a `REPLACE` leaves `handlers` NULL, and the next load computes it.

Perl's `quest::` API is the `quest` table in Lua: `quest.say("Hail!")`, `quest.summonitem(13005)`. It was generated from Perl's (`zone/lua_quest_api.cpp`) and, now that Perl is gone, is maintained by hand.

## Converting Perl quests

`utils/quests/convert/pl2lua.py ROOT SCRIPT.pl ...` writes `SCRIPT.lua` in the quest format. Plugins (`plugins/*.pl`) become `lua_modules/plugins/*.lua`, loaded by `lua_modules/plugin.lua`; the few that used Perl-only machinery (DBI, `pack`) are written by hand in `utils/quests/convert/plugins/` and installed with them.

The converter parses the Perl and keeps its meaning through `hs_perl` (`zone/lua/hs_perl.lua`, built into the zone):

- **Truth and values:** `0`, `"0"`, `""` and undef are false (`P.t`); text and numbers convert as Perl converts them (`P.s`, `P.n`); hash keys are strings (`P.k`); arrays are 1-based in Lua, so `$a[0]` becomes `a[1]`.
- **Regexes:** Perl regexes run on the `perlre` library (`zone/lua_regex.cpp`); `$1` is `P.c[1]`. A plain-word match on the say text becomes `e.message:findi("word")`.
- **Event variables:** `$client`, `$npc`, `$text`, `$name`, `$ulevel`, `%itemcount`, `%qglobals`, `$item1`… become their Lua sources (`e.other`, `e.self`, `e.message`, `P.itemcount(e)`…). Plugins read them with `plugin.val`.
- **Bindings:** Lua's bindings check argument types where Perl converted, so arguments are converted to each binding's parameter types, read from the binding sources. Perl methods Lua lacked were added (`Popup2`, `SignalClient`, `SilentMessage`, `GetPetID`, `GetEquipmentMaterial`…); a few are renamed (`MarkCompassLoc` → `MarkSingleCompassLoc`, `SendIllusion` → `SendIllusionPacket`), and methods returning lists go through `P.entries`.
- **Nesting:** `P.handlers` wraps a file's handlers so that an event running inside another (a spawn during a hand-in) does not disturb the outer event's state.

The conversion is checked against the Perl's own behaviour; see `docs/server/quest-tests.md`.

## Perl is gone

The server no longer runs Perl. The embedded interpreter (`embperl`, `perlbind`), the Perl bindings, the `EQEMU_BUILD_PERL` option and the `.pl` quests and plugins were deleted in one commit, after the conversion above passed its recorded tests. `ServerReload::Type::PerlExportSettings` stays in the enum, unused, so the reload numbers after it keep their values; the `perl_event_export_settings` table is left in old databases and nothing reads it. `utils/quests/runner/runner.pl` stays as the record of how the tests were made: it needs only a system Perl and is not part of the server.

