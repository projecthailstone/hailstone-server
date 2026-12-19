# Quest tests

`utils/quests/runner` runs a quest script outside the server, on a mock world, and prints what it did: what was said and emoted, items and money given, globals set, timers, signals, and the hand-in items returned. Tests were recorded from the Perl quests before Perl was deleted; a converted quest passes when it does the same.

## Running

```sh
# Perl (before deletion): run each script's generated cases, write .tests/<script>.json
utils/quests/runner/qtest.py record ROOT [SCRIPT.pl ...]
# Lua: run the cases recorded for the script and compare
utils/quests/runner/qtest.py check ROOT [SCRIPT.lua ...] [-v]
# Lua: run each script's generated cases and report Lua errors
utils/quests/runner/qtest.py smoke ROOT [SCRIPT.lua ...]
utils/quests/runner/qtest.py cases ROOT SCRIPT
# Lua: record the script's own traces where none are recorded yet (hand-written Lua has none)
utils/quests/runner/qtest.py record-lua ROOT [SCRIPT.lua ...] [--force]
# two versions of a quests folder: both versions' cases on both, same mock state per case; 0 differences is the goal
utils/quests/runner/qtest.py diff BEFORE AFTER [SCRIPT.lua ...] [-v]
```

`check` and `smoke` also take `--json`: one `QTEST-RESULT {...}` line per script besides the text (hs-control's test jobs read them, [management.md](management.md) slice 5), and `smoke` then exits 1 when a script has errors. A build copies the runner to `build/tools/quest-runner/` (with the zone's `hs_perl.lua` and `hs_quest_data.lua` in `lua/`), and an install to `tools/quest-runner/` with `quest_runner_lua` in `bin/`; hs-control runs it from there.

`ROOT` is a quests folder (an export of `quest_scripts`). The Lua host is `build/bin/quest_runner_lua` (Lua 5.5 with the zone's compatibility layer and `perlre`, and, as in the zone, without `os.exit`, `os.execute`, `io.popen` and `os.setlocale`: [zone-hosts.md](zone-hosts.md) 3.7); the Perl side is `runner.pl` on the system Perl.

## Cases

Each case is one event with its inputs. The cases come from the script itself: every say pattern it matches (one text per alternative), every hand-in it checks (with and without the money it asks for), every timer and signal it handles, spawn, death, waypoints, combat, and variants with the qglobals and faction it tests. The spawn handler runs first, unrecorded, as the zone runs it. For a Lua script, handlers are found both as `function event_x(e)` and as `x = function(e)` in a `quest.<kind>(target, {...})` table; say texts come from `findi` and `P.m(e.message, [[rx]], "i")`, hand-ins from `check_turn_in` and from `plugin.check_handin(P.itemcount(e), ...)` (several in one `if` make one hand-in).

## The mock world

`mock_state.json` is shared by both runners: the client and NPC (name, race, class, level, faction), which calls are queries and what they answer, which answer objects, and which return lists. Every other call is recorded with its arguments and answers 1. Hand-ins follow `NPC::CheckHandin`: money must match exactly, items are taken from one bucket for the event, and what is left is returned at the end. Randomness is fixed (the lowest choice).

## Quest data

A script that calls `quest.data(name[, hooks])` ([quest-data.md](quest-data.md)) runs in the runner as in the zone: `runner.lua` reads `ROOT/quest_data/<name>.json`, compiles it with the compiler world publishes with (`hs_quest_compile`, linked into `quest_runner_lua`, without the reference checks) and attaches it with the zone's own engine, `zone/lua/hs_quest_data.lua`. `quest.data` outside an NPC script, a say or trade that is both Lua and data, a hook the rules name but the script lacks, a document that does not compile, and a missing `quest_data/<name>.json` are load errors (the zone only logs the last one); the check runs after the script's chunk, so a `function event_say(e)` below the `quest.data` call is caught too. `qtest.py smoke` and `cases` add the cases made from the data: each keyword as written and inside a sentence, a text matching nothing, each hand-in exactly, with an extra item, with extra money and one item short, the say cases again on both sides of every say rule's condition boundaries and the trade cases on both sides of every trade rule's (faction 1, the bound, the bound + 1, 9 and none; levels; class; qglobals and buckets set, unset, equal and other). A quest that would make more than 400 cases runs the first 400 and prints a warning naming what was dropped. `qtest.py check` does not make cases: it replays the cases recorded in `.tests/<script>.json`, so after a data edit (a new keyword, a new condition) only `smoke` and `cases` see the new cases until the traces are recorded again (`fixtures/run.sh --record` for the fixtures; `record-lua`, slice 4, for converted quests). A case can take state away with `"unset": {"client": ["faction_level"]}` and give buckets with `"state": {"client": {"buckets": {...}}}`.

`utils/quests/runner/fixtures/run.sh` runs the hand-made fixtures: `good/` must smoke clean and match its reviewed traces in `good/.tests`, `bad/` must be refused with each message (`--record` rewrites the traces; review the diff).

## Comparing

Values compare as Perl sees them: `5`, `5.0` and `"5"` are one value, and a boolean is `1` or `0`. A case whose Perl run failed is skipped. Calls that are one call in the zone compare as one (`same_call`): `quest.exp` is `Client:AddEXP`, `quest.ding` is `SendSound`, `quest.signalwith` is `eq.signal` (a wait of 0 is no wait), `quest.depop`/`depop_withtimer` are `eq.depop`/`depop_with_timer`, `quest.settimer(n, s)` is `eq.set_timer(n, s * 1000)`, `quest.spawn2` is `eq.spawn2`, and a binding's default argument is written out (`quest.faction` temp 0, `quest.givecash` missing coins 0). The quest data engine uses one of each pair, so a converted quest compares equal to the script it came from.

`diff BEFORE AFTER` (quest-data.md section 8, built in slice 4) runs, for each script, the union of BEFORE's and AFTER's cases (so the cases made from AFTER's quest data run against the old Lua too) on both folders and compares the traces; an error message naming the folder compares with the folder's name taken out. With no scripts it takes those that differ between the two folders or whose quest data does. It runs every data case of a script (the 400-case limit is for `smoke`, `cases` and `record-lua`), and the Lua cases include each `and`-joined `plugin.check_handin` alone. It is what `utils/quests/convert/lua2data.py --write` runs. `record-lua` writes `.tests/<script>.json` with `"source": "lua"` for scripts that have none, so `check` can hold a script to its own Lua behaviour from then on, through a conversion to data and later edits.

`GetGM` answers a boolean (`false`), as the binding does; a mock `0` would be true in Lua. A faction condition's "no faction" case is made only for `quest.faction_level()` (form `quest`), since `Client:GetFaction` always has a level, and a class case sets `class_name` with `class`.

## Results (December 2026)

3,718 Perl quests and 40 plugins on the test server. Five files failed to parse; four were fixed in the converter, and one (`utility/comments-helper-generator.pl`) is a developer tool, not a quest. One `.pl` was shadowed by a `.lua` of the same name and never ran.

Of 3,713 converted quests with recorded cases, 3,704 match the Perl on every case, and a smoke run of all 3,713 found no Lua errors. In the other 9, the Lua does what the script meant and the Perl did not:

- `quest::ding;` without parentheses (3 scripts) was a bareword in the test runner's Perl, where the API is loaded late; the server called it.
- `"$name's"` (2) is `$name::s` to Perl, an empty variable; the Lua says the name.
- `"...@-..."` (1) interpolated Perl's `@-` array; the Lua keeps the text.
- `MarkCompassLoc` (2) is `MarkSingleCompassLoc` in Lua: the same call.
- `oggok/Kogna` (1) has say code outside any handler, which ran only in the test runner's Perl.
