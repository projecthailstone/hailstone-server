# Quest data: conversations and turn-ins as data

Status: **built** (phase two step 4, wave 10): all ten slices Q1 to Q10 are built and merged on `phase2/step4-content-db`, and the test server's quests were converted with Q8's tooling, all 16 batches imported and applied (11.7, 11.9). The live tests were run by the integrator at each wave's merge. Left for later: the conversation and turn-in editors in the GUI are management.md slice M9 (wave 10, beside this documentation); the zone Lua sandbox is step 5 (owner's answer 34); the 37 quests reading nil qglobal globals are a separate fix (answer 30). Note: section 11 has two "11.6" headings, slice 7 and slice 10, both referred to by that number elsewhere.

The design: phase two step 4, slice "The common patterns are data". Revised after review (section 14 lists what changed). **Built: slice 1 (Q1)**, the draft tables, canonical JSON, `WriteDraft`/`DeleteDraft` and `quest_data/` in `quests:export/import` (section 11, "Slice 1 as built"), and **slice 2 (Q2)**, the compiler, validation, kind registry, `quest-data:check/show/get/schema` and `common/perl_regex` (section 11.1 lists how it differs from this text), **slice 3 (Q3)**, the engine `zone/lua/hs_quest_data.lua` and the test runner's `quest.data` (section 11.2), and **slice 4 (Q4)**, the converter `utils/quests/convert/lua2data.py` with `--report`, and `qtest.py diff` / `record-lua` (section 11.3), and **slice 5 (Q5)**, publishing: the domain-22 handler, `hs_quest_published` with its reconcile, and drift in `#content status` (section 11.4), and **slice 6 (Q6)**, the zone side: `quest.data`, `quest_scripts.data_name`, the batch load, the prepare/swap pair at the registry's swap and `#questdata` (section 11.5), and **slice 10 (Q10)**, the Find window's flags from quest data (section 11.6), and **slice 9 (Q9)**, the editor contract: `quest-data:put`/`quest-data:delete` with `base_hash` and audit, the `hs_quest` document descriptor and the `hs_quest` audit key of `quest_data.import` rows (section 11.8), and the tooling of **slice 8 (Q8)**, the bulk conversion by zone in batches (`batches.py`, `q8_batch.sh`, `q8_live.sh`; section 11.7; the conversion of the test server itself is run live by the integrator, batch by batch), and wave 8's **W7F** check of the fully converted server with its two fixes (client `GetItemAt` in Lua, the death and resurrection experience above level 89; section 11.9). **Slice 7 (Q7)**, history, undo and rollback for quest data, is built too (section 11.6, "Slice 7 as built").

The plan (Step 4, "Quest format"): *keyword conversations, faction checks, turn-ins and rewards are data. Lua is attached only where real logic is needed.* This document says what that data is, where it lives, how the zone runs it, how today's Lua quests become data without changing what players see, how the test runner proves that, and how the management editors will edit it.

It builds on five things, three that exist and two designed in parallel:

- `quest_scripts` and its attach index ([quests.md](quests.md); `common/database/script_store.h`).
- The Lua quest format `quest.npc(target, {say = ..., trade = ...})` (`zone/lua_quest_api_extra.cpp:150`) and `hs_perl` (`zone/lua/hs_perl.lua`).
- The quest test runner ([quest-tests.md](quest-tests.md); `utils/quests/runner/`).
- The content feed's apply, journal and version ([content-feed.md](content-feed.md); `common/content_feed.*`, `world/world_content_feed.cpp`, `zone/zone_content_feed.cpp`).
- The content registry ([content-registry.md](content-registry.md)): server-only domains, the apply on a world worker (`hs::content::Applier`), `#content check/undo/rollback`, `hs_content_versions`, `hs_content_history`, and the zone's swap point `ZoneContentRegistry::SwapIfPrepared` with the `ServerOP_HailstoneContentTaken` ack. And the management system ([management.md](management.md)): change sets, hs-control's publish, the audit log (`common/hs_audit`).

**Order** (slice ids `Q1`...`Q10` in [step4-plan.md](step4-plan.md), which merges all four designs): slices 1-4 here need nothing from those two. Publishing (Q5) lands after hailstone-native.md N1 (the domain table, `ServerOnly`, the `DomainHandler` interface) and content-registry.md R3b (worker apply, `force_bump`, server-only domains, `Row.hashed`). The zone side (Q6) lands after R3c (the swap point and `Taken`) and hailstone-native.md N5 (the `handlers` scan that `data_name` joins). History and undo (Q7) land after R6. The editor contract (Q9) lands after management.md M2 (audit) and M6 (content change sets and descriptors). The Find window hook (Q10) lands after Q6 and N5.

## 1. What the quests are today (measured)

Measured on the test server's quests (`~/Documents/github/hailstorm-server/test-server/runtime/quests`, commit `4c0c49d`, all Lua) with a line classifier: every statement of a say or trade handler is put in one class (keyword test, hand-in test, faction test, other gate, speech, reward, item return, extended action) or counted as logic. The classifier is a heuristic (regexes over the two code styles the tree has: pl2lua output and hand-written PEQ Lua); the converter's runner check (section 7) gives the exact numbers.

7,900 quest files (outside `lua_modules/`, `plugins/`, `mods/`): 3,717 converted from Perl, 4,183 written in Lua.

| Class of file | Files | Share of all | Share of files with say or trade |
|---|---:|---:|---:|
| A. say/trade only, keywords, speech, hand-ins, rewards | 2,149 | 27.2% | 47.3% |
| B. as A, plus faction, level, class, qglobal or task gates | 108 | 1.4% | 2.4% |
| B2. as B, plus simple world actions (signal, depop, spawn, timer start, random reward) | 351 | 4.4% | 7.7% |
| **Entirely data (A + B + B2)** | **2,608** | **33.0%** | **57.4%** |
| C2. say and trade are data; other events (spawn, timer, signal, combat...) need Lua | 506 | 6.4% | 11.1% |
| **Say and trade all data (A + B + B2 + C2)** | **3,114** | **39.4%** | **68.5%** |
| D. say/trade at most 20% logic lines (data plus a hook or two) | 700 | 8.9% | 15.4% |
| F. mostly logic | 731 | 9.3% | 16.1% |
| E. no say or trade handler (encounters, event mobs, item, spell, zone scripts) | 3,284 | 41.6% | - |
| no handlers at all | 71 | 0.9% | - |

By handler: 3,282 of 4,269 say handlers (76.9%) and 2,383 of 3,103 trade handlers (76.8%) have no logic line. Without gates or extended actions: 2,879 say (67.4%) and 1,832 trade (59.0%).

Other counts that shape the design:

- 13,439 keyword tests (`findi`). Only 36 (in 18 files) contain a Lua pattern character; 51 files match with Perl regexes (`P.m(e.message, ...)`).
- Say chains: 1,342 files use `if/elseif` (first match wins), 1,058 use a run of separate `if`s (every match fires; the Perl style).
- 8,508 `[bracket]` phrases in text; 1,403 explicit `eq.say_link`/`quest.saylink` calls.
- Hand-ins: 2,274 `item_lib.check_turn_in`, 3,918 `plugin.check_handin`; 94 ask for money; 1,072 `QuestReward` calls (mostly `{itemid = N}`).
- 51 `if` lines in 39 files test the hand-in first and a condition after it in one `and` (`if plugin.check_handin(...) and e.other:GetLevel() >= 55`). 12 calls give random cash (`GiveCash(math.random(10), ...)`), among them `qeynos/Captain_Tillin.lua`.
- Two spellings of most rewards are in use, and some differ in what they do (section 3.5): `quest.say` 11,273 vs `e.self:Say` 8,667; `quest.faction` 3,360 vs `e.other:Faction` 2,923; `quest.givecash` 166 vs `e.other:GiveCash` 229.
- 162 files call `plugin.try_tome_handins`; 3 use multi-quest.

The classifier is in the session scratchpad (`classify.py`); slice 4 turns it into `utils/quests/convert/lua2data.py --report`.

## 2. Decisions in short

Each is repeated where it applies, marked **Decision:**.

1. Drafts are relational tables in the content DB, not a Lua table in `quest_scripts`.
2. Data never attaches by itself; an NPC script calls `quest.data(name)`. `quest_scripts` stays the only attach index.
3. A whole say handler or a whole trade handler is data or Lua; never a mix of rules. Small logic inside a data rule is a named hook.
4. The engine is Lua, built into the zone like `hs_perl`. C++ validates and compiles (world) and loads (zone).
5. World publishes a compiled form (a Lua table constructor) to `hs_quest_published`; zones read only that.
6. Publishing is the registry's apply (`#content apply`, or hs-control's publish): quest data is server-only domain 22, shares the version, the history and undo, and is never sent to clients.
7. Changed handlers appear and disappear live: the zone prepares the new tables when the version arrives and swaps them at the registry's swap point, with items and spells.
8. Keywords match as `contains` (default), `pattern` (exactly `findi`) or `regex` (perlre).
9. Order is the rule list's order; each rule has its own `stop`.
10. A trade rule's conditions are tested before its hand-in by default; a rule can mark them after the hand-in, for the Lua that tested them that way.
11. Where two Lua spellings do different things, the rule keeps which one (`form`).
12. No client change and no new capability bit.

## 3. The data

### 3.1 Where it lives

**Decision:** drafts are tables in the content database, not a declarative Lua table in `quest_scripts`. Forms map onto rows; the server can check every reference (item, faction, spell, task, NPC type) with SQL; questions like "which quests give item 10070" or "which NPCs take hand-ins" are queries. A Lua table would need a Lua parser and printer in the GUI that keeps comments and layout.

For change sets, history and audit, one quest is **one row**: its canonical JSON document (3.2), keyed by `name`. The five tables are how that document is stored and queried; nothing outside `common/quest_data_store.*` writes them (section 9).

Keywords and hand-in items get their own tables (they are what tools search). Conditions and actions are a `kind` plus JSON arguments, checked against one kind registry (3.4, 3.5).

**Decision:** conditions and actions store their arguments as JSON, not one column per argument. There are about 25 kinds with different arguments; one generic table with `n1..n6` would be unreadable in SQL and still need the registry. `JSON_VALUE(args, '$.item')` answers the reference queries.

All tables are made by world when missing (like `quest_scripts`, `common/database/script_store.cpp:343`). They are content tables on the `content_db` connection; `common/database/db_roles.cpp` needs no entry (only runtime and logs tables are listed there, `db_roles.cpp:65`).

`hs_quest`: one row per data quest.

| column | type | |
|---|---|---|
| `id` | INT UNSIGNED AUTO_INCREMENT PK | internal; never in the JSON, history or change sets |
| `name` | VARCHAR(64) NOT NULL UNIQUE | stable key, ASCII `[A-Za-z0-9_#./-]`, no `..`, no leading `/`. The converter uses the script's path without `.lua`: `qeynos/Captain_Tillin`. 64 because it is the journal key (`hs_content_feed.row_key`, `content_feed.h:43`). The longest path on the test server is 56. |
| `title` | VARCHAR(128) NOT NULL DEFAULT '' | for editors ("Gnoll bounty") |
| `return_items` | ENUM('rule','always') NOT NULL DEFAULT 'rule' | after a trade: `rule` leaves unused items to the server's catch-all (`zone/trading.cpp:650`, rule `Items:AlwaysReturnHandins`), as `plugin.return_items` (a no-op) did; `always` calls `NPC::ReturnHandinItems`, as `item_lib.return_items` did |
| `enabled` | TINYINT NOT NULL DEFAULT 1 | 0 publishes the quest with no rules |
| `notes` | TEXT | |
| `updated_at` | TIMESTAMP ON UPDATE | not hashed |
| `updated_by` | VARCHAR(64) | `import`, `lua2data`, `restore`, or the editor's admin name; not hashed |

**Decision:** no `rev` column. The optimistic lock is management.md's `base_hash`: SHA-256 of the quest's canonical JSON. One lock rule for quests and every other change set row.

`hs_quest_rule`: one row per say rule or trade rule.

| column | type | |
|---|---|---|
| `id` | INT UNSIGNED AUTO_INCREMENT PK | internal |
| `quest_id` | INT UNSIGNED NOT NULL | `hs_quest.id`, ON DELETE CASCADE |
| `event` | ENUM('say','trade') NOT NULL | |
| `seq` | SMALLINT UNSIGNED NOT NULL | order; UNIQUE (`quest_id`, `event`, `seq`) |
| `stop` | TINYINT NOT NULL DEFAULT 1 | stop looking at later rules of this event once this one fired |
| `cond_when` | ENUM('before','after') NOT NULL DEFAULT 'before' | trade only: conditions tested before or after the hand-in (4.2) |
| `platinum`, `gold`, `silver`, `copper` | INT UNSIGNED NOT NULL DEFAULT 0 | trade only: the money the hand-in must have, exactly |
| `note` | VARCHAR(255) NOT NULL DEFAULT '' | |

`hs_quest_keyword`: the say rule fires when any keyword matches (OR).

| column | type | |
|---|---|---|
| `rule_id` | INT UNSIGNED NOT NULL | ON DELETE CASCADE |
| `seq` | TINYINT UNSIGNED NOT NULL | PK (`rule_id`, `seq`) |
| `match` | ENUM('contains','pattern','regex') NOT NULL DEFAULT 'contains' | 3.3 |
| `text` | VARCHAR(255) NOT NULL | |

A say rule without keywords matches any text (the `else` at the end of a chain).

`hs_quest_handin`: the trade rule's required items.

| column | type | |
|---|---|---|
| `rule_id` | INT UNSIGNED NOT NULL | ON DELETE CASCADE |
| `item_id` | INT UNSIGNED NOT NULL | PK (`rule_id`, `item_id`) |
| `count` | SMALLINT UNSIGNED NOT NULL | 1 or more; `check_turn_in({item1 = 13915, item2 = 13915})` is one row with count 2 |

A trade rule with no items and no money never fires (it could only match a trade holding nothing; `zone/npc.cpp:4414`).

`hs_quest_cond`: conditions, all must hold (AND).

| column | type | |
|---|---|---|
| `rule_id` | INT UNSIGNED NOT NULL | ON DELETE CASCADE |
| `seq` | TINYINT UNSIGNED NOT NULL | PK (`rule_id`, `seq`); conditions are tested in this order and stop at the first false (Lua's `and`) |
| `kind` | VARCHAR(24) NOT NULL | 3.4 |
| `args` | TEXT NOT NULL, CHECK (JSON_VALID(args)) | |

`hs_quest_action`: what the rule does, in order.

| column | type | |
|---|---|---|
| `rule_id` | INT UNSIGNED NOT NULL | ON DELETE CASCADE |
| `seq` | SMALLINT UNSIGNED NOT NULL | PK (`rule_id`, `seq`) |
| `kind` | VARCHAR(24) NOT NULL | 3.5 |
| `args` | TEXT NOT NULL, CHECK (JSON_VALID(args)) | |

`hs_quest_published`: what zones run. Written only by the publish code (section 5), inside the journal's transaction.

| column | type | |
|---|---|---|
| `name` | VARCHAR(64) PK | |
| `version` | INT UNSIGNED NOT NULL, KEY | content version at which this row last changed |
| `json_hash` | BIGINT UNSIGNED NOT NULL | FNV-1a of the canonical JSON (`hs::content::Hash`); equals the journal's hash for this key. Used to find drift (5.4) |
| `hash` | BIGINT UNSIGNED NOT NULL | FNV-1a of `body`; the zone checks it before loading |
| `deleted` | TINYINT NOT NULL | tombstone: the draft is gone |
| `has_say`, `has_trade` | TINYINT NOT NULL | the compiled quest has say / trade rules (Find window, section 10) |
| `hooks` | VARCHAR(1024) NOT NULL | hook names the rules call, comma-separated |
| `body` | MEDIUMTEXT NOT NULL | the compiled form (3.7); empty for a tombstone |

**Decision:** zones read only `hs_quest_published`, never the drafts. An admin's half-finished edit cannot reach players between an apply and a zone's reload, and a zone booted later gets exactly the last applied state.

### 3.2 The git form and the canonical JSON

`quests:export` writes each draft to `quest_data/<name>.json` in the quests repository, beside the scripts; `quests:import` reads them back. One transaction covers `quest_scripts` and the quest tables, so an import that fails changes neither. The script store skips `quest_data/` (it is not a script folder).

**Decision:** one canonical JSON document per quest: keys in a fixed order, tab indent, arrays in `seq` order, `\n` line ends, no internal ids, no `updated_*`. Export then import then export is byte-identical, and one changed reply is a one-line diff. The same bytes are the git file, the journal's hashed value, the history's `row_data`, the change set's `new_row`, the audit's before and after, and the editor's form model.

```json
{
	"format": 1,
	"name": "qeynos/Captain_Tillin",
	"title": "",
	"return_items": "always",
	"enabled": true,
	"notes": "",
	"say": [
		{
			"keywords": [{"match": "contains", "text": "hail"}],
			"stop": true,
			"conditions": [],
			"actions": [
				{"kind": "say", "form": "say", "text": "Hail, {name}! Spend your time wisely in the city of Qeynos. ..."}
			]
		}
	],
	"trade": [
		{
			"items": [{"item": 13915, "count": 4}],
			"money": {"platinum": 0, "gold": 0, "silver": 0, "copper": 0},
			"stop": true,
			"conditions_when": "before",
			"conditions": [],
			"actions": [
				{"kind": "say", "form": "say", "text": "Very good! One less gnoll the people of Qeynos need to fear. ..."},
				{"kind": "item", "form": "client", "item": 10070},
				{"kind": "item", "form": "client", "item": 10070},
				{"kind": "item", "form": "client", "item": 10070},
				{"kind": "item", "form": "client", "item": 10070},
				{"kind": "ding"},
				{"kind": "faction", "form": "client", "faction": 219, "value": 4, "temp": 0},
				{"kind": "exp", "amount": 28000}
			]
		},
		{
			"items": [{"item": 18912, "count": 1}],
			"money": {"platinum": 0, "gold": 0, "silver": 0, "copper": 0},
			"stop": true,
			"conditions_when": "before",
			"conditions": [],
			"actions": [
				{"kind": "say", "form": "say", "text": "So, an assassin has been sent to Qeynos! ..."},
				{"kind": "ding"},
				{"kind": "exp", "amount": 500},
				{"kind": "cash_random", "form": "client", "copper": 10, "silver": 10, "gold": 10, "platinum": 10}
			]
		}
	]
}
```

### 3.3 Say rules

The engine gets `e.message`. For each say rule in order:

1. The rule matches if it has no keywords, or any keyword matches:
   - `contains`: the keyword occurs in the text, ignoring ASCII case. For a keyword without Lua pattern characters (`^$()%.[]*+-?`) this is exactly `e.message:findi(kw)` (`lua_modules/string_ext.lua`: it turns letters into `[aA]` classes and runs `string.find`).
   - `pattern`: exactly `findi`: a Lua pattern, letters made case-free the same way. The converter uses it for the 36 keywords with pattern characters.
   - `regex`: perlre with flag `i`, as `P.m(e.message, rx, "i")` (`zone/lua_regex.cpp`). For the 51 Perl-regex files.
2. Then every condition must hold (3.4).
3. Then the actions run in order (3.5).
4. If `stop`, no later say rule is looked at.

An `if/elseif` chain is a list of rules with `stop = true`. A run of separate `if`s is a list with `stop = false`. A gate around a group of keywords (`if FindTomer == 1 then if hail ... end if dogs ... end end`) becomes the gate's condition copied onto each rule of the group. A nested gate inside an `elseif` chain, where the outer test matching but the inner failing must still end the chain, becomes the gated rule plus a rule with the same keywords, no condition, no action and `stop = true` right after it.

**Decision:** one `stop` flag per rule instead of a per-quest "first/all" mode. It expresses both chain styles and the nested case above, and the editor shows it as a checkbox.

`[bracket]` text in replies needs nothing: `Mob::Say` and the say paths inject saylinks when `Chat:AutoInjectSaylinksToSay` is on (`common/ruletypes.h:954`, `common/say_link.cpp:331`), and a clicked link sends its text as a say. Explicit links are template tokens (3.6). The validator warns when a reply links a phrase that no say rule of the quest matches (a dead link); it does not refuse.

### 3.4 Conditions

| kind | args | true when | as the Lua did |
|---|---|---|---|
| `faction` | `op`, `level` (1 ally .. 9 scowls), `form` | the client's faction level with the NPC compares | `quest`: `quest.faction_level()` (`zone/lua_quest_api_extra.cpp:29`); no faction (nil) compares as 0, as `P.n(nil)` did. `client`: `e.other:GetFaction(e.self)` (`lua_modules/client_ext.lua:64`, uses `GetRace` where `quest` uses `GetFactionRace`) |
| `level` | `op`, `value` | `e.other:GetLevel()` compares | |
| `class` | `op` (`eq`/`ne`), `class` (1-16) | `e.other:GetClass()` | the converter maps `GetClassName() == "Monk"` to the id |
| `race` | `op`, `race`, `form` (`race`/`base`) | `GetRace()` / `GetBaseRace()` | |
| `deity` | `op`, `deity` | `GetDeity()` | |
| `gm` | `value` (bool) | `e.other:GetGM()` | |
| `qglobal` | `name`, `op` (`set`, `unset`, `eq`, `ne`, `lt`, `le`, `gt`, `ge`), `value` | the qglobal of `eq.get_qglobals(e.self, e.other)` | numeric ops convert like `P.n` (text that is not a number is 0); `eq`/`ne` compare text like `P.s`. Read once per event, as `P.qglobals` (`hs_perl.lua:361`) |
| `bucket` | `key`, `op`, `value` | `e.other:GetBucket(key)` | |
| `task_active` | `task` | `e.other:IsTaskActive(task)` | |
| `task_activity` | `task`, `activity` | `e.other:IsTaskActivityActive(task, activity)` | |
| `spell_scribed` | `spell` | `e.other:HasSpellScribed(spell)` | |
| `hook` | `name` | `hooks[name](e)` returns a true Lua value | 3.8 |

Every condition also takes `"not": true`. `op` is one of `eq ne lt le gt ge`.

### 3.5 Actions

| kind | args | runs |
|---|---|---|
| `say` | `text` (template, 3.6), `form` | `say`: `e.self:Say(text)` (`Mob::Say`, `zone/lua_mob.cpp:800`). `quest_say`: `quest.say(text)` (journalled, `zone/questmgr.cpp:164`). `emote`: `e.self:Emote`. `quest_emote`: `quest.emote`. `shout`: `e.self:Shout`. `message`: `e.other:Message(color, text)` (arg `color`). `me`: `quest.me(text)` |
| `item` | `item`, `charges` (optional), `form` | `client`: `e.other:SummonItem(item[, charges])`. `quest`: `quest.summonitem(item[, charges])` (`questmgr.cpp:188`) |
| `item_random` | `items` (2-32 ids) | `quest.summonitem(quest.ChooseRandom(...))` |
| `exp` | `amount` | `e.other:AddEXP(amount)`; `quest.exp` is the same call (`lua_client.cpp:289`, `questmgr.cpp:1213`) |
| `cash` | `copper`, `silver`, `gold`, `platinum`, `form` | `quest`: `quest.givecash` (`Client::CashReward`, `questmgr.cpp:1418`). `client`: `e.other:GiveCash` (`client_ext.lua`: `AddMoneyToPP` and its own message) |
| `cash_random` | `copper`, `silver`, `gold`, `platinum` (each a maximum, 0 to 1,000,000), `form` | as `cash` with each coin `math.random(max)` (1 to max), and 0 where the maximum is 0. The converter writes it for `GiveCash(math.random(a), math.random(b), ...)` with literal maxima (12 calls today, Captain Tillin among them). The runner's `math.random(n)` returns 1 (`utils/quests/runner/runner.lua:423-427`), on both sides of a diff |
| `faction` | `faction`, `value`, `temp`, `form` | `quest`: `quest.faction` (`questmgr.cpp:1600`: base class, base race, skipped while the NPC is charmed). `client`: `e.other:Faction` (`client_ext.lua:1`: current class) |
| `ding` | | `e.other:SendSound()` (`quest.ding` and `Client:Ding` are this) |
| `quest_reward` | `copper`, `silver`, `gold`, `platinum`, `item`, `exp` | `e.other:QuestReward(e.self, {...})` |
| `spell` | `spell`, `form` | `npc_cast`: `e.self:CastSpell(spell, e.other:GetID())`. `selfcast`: `quest.selfcast(spell)` |
| `qglobal_set` | `name`, `value`, `options`, `duration`, `form` | `set`: `quest.setglobal`. `tar`: `quest.targlobal` (args `npc`, `char`: `"self"` for the client, `zone`: `"self"` or an id) |
| `qglobal_delete` | `name` | `quest.delglobal(name)` |
| `bucket_set` | `key`, `value`, `expires` | `e.other:SetBucket(key, value[, expires])` |
| `bucket_delete` | `key` | `e.other:DeleteBucket(key)` |
| `task_assign` | `task` | `e.other:AssignTask(task)` |
| `task_update` | `task`, `activity`, `count` | `e.other:UpdateTaskActivity(task, activity, count)` |
| `signal` | `npc_type`, `signal`, `delay` | `eq.signal(npc_type, signal[, delay])` |
| `depop` | `form` | `now`: `eq.depop()`. `timer`: `eq.depop_with_timer()` |
| `spawn` | `npc_type`, `grid`, `x`, `y`, `z`, `heading`, `form` | `spawn2`: `eq.spawn2(...)`. `unique`: `eq.unique_spawn(...)` |
| `timer` | `name`, `seconds` | `eq.set_timer(name, seconds * 1000)`; the timer's handler is Lua |
| `hook` | `name` | `hooks[name](e)` |

**Decision:** keep the API spelling (`form`) where two spellings behave differently, and give new rules the `quest` form by default. The converted quests must do exactly what they did (a player under an illusion gets different faction from `Client:Faction` than from `quest.faction`); normalising them is a separate, visible change for the owner to approve. Where both spellings are the same call (`exp`, `ding`), there is one form.

**Decision:** `cash_random` is an action, not a hook. Random coin rewards are a pattern, not logic, and without it the trade handler of the flagship NPC (Tillin) would stay Lua.

`form = client` for `cash`, `cash_random` and `faction` calls the method of `lua_modules/client_ext.lua` by name, exactly what the script called. That module is content (`quest_scripts`); if it is missing, the action fails with the same error the script would have had.

### 3.6 Text templates

A reply is text with tokens. The compiler turns it into a list of pieces; the engine joins them at run time.

| token | becomes | counted for the length limit as |
|---|---|---|
| `{name}` | `e.other:GetName()` | 64 |
| `{cleanname}` | `e.other:GetCleanName()` | 64 |
| `{race}` | `e.other:GetRaceName()` | 32 |
| `{class}` | `e.other:GetClassName()` | 32 |
| `{npc}` | `e.self:GetCleanName()` | 64 |
| `{link:TEXT}` | `eq.say_link("TEXT")` | 2 × TEXT + 64 |
| `{link:TEXT\|LABEL}` | `eq.say_link("TEXT", false, "LABEL")` | TEXT + LABEL + 64 |
| `{silent:TEXT\|LABEL}` | `eq.say_link("TEXT", true, "LABEL")` | TEXT + LABEL + 64 |
| `{{` and `}}` | a literal brace | 1 |

An unknown token, an unclosed `{`, or a `|` or `}` inside a link that is not escaped, is an error. The converter writes a token only where the Lua built the same text (`"Hail, " .. e.other:GetName() .. "!"`, `string.format("...%s...", e.other:GetName())`); any other expression keeps the handler in Lua.

### 3.7 The compiled form

World compiles a draft into a Lua table constructor and nothing else: no function, no call, no variable. Strings are written with `%q` escaping. Example (shortened):

```lua
return {format=1,name="qeynos/Captain_Tillin",return_items="always",hooks={},
say={{stop=true,kw={{"c","hail"}},cond={},act={{"say",form="say",t={"Hail, ",{"name"},"! Spend your time wisely ..."}}}}},
trade={{stop=true,when="before",items={["13915"]=4},money={0,0,0,0},cond={},act={{"say",form="say",t={"Very good! ..."}},{"item",form="client",item=10070},{"ding"},{"faction",form="client",faction=219,value=4,temp=0},{"exp",amount=28000}}}}}
```

`contains` keywords are stored lower-cased; `pattern` keywords are stored already made case-free (the `findi` transform), so the engine runs plain `string.find`.

**Decision:** publish compiled Lua text, not the JSON. No JSON decoder is needed in the zone or the runner, and one compiler (C++) produces what both run.

The zone checks `FNV-1a(body) == hash` (the published row's own hash, written in the same statement) and then loads it with `load(body, "=quest_data:" .. name, "t", {})`. The empty environment and text mode stop accidents (a stray global, a binary chunk); they are not a security boundary. A body can still loop or build a huge table. **The content DB is trusted**, as `quest_scripts` already is: anyone who can write it can ship any Lua today. The hash check catches a truncated or hand-edited row; it does not stop someone with write access.

### 3.8 Mixing with Lua

A script uses data with one call:

```lua
quest.data(name [, hooks])
```

It is called at the top level of an NPC script. It finds the calling chunk's environment the way `QuestRegister` does (`zone/lua_quest_api_extra.cpp:150-172`: the main chunk's `_ENV` upvalue) and installs `event_say` and `event_trade` there when the published quest has say and trade rules. The other handlers stay in the script.

**Decision:** `quest.data` works only in `npc_<id>` packages (`LuaParser::LoadNPCScript`, `zone/lua_parser.cpp:1011`). In any other package (`player`, `global_player`, `global_npc`, `item_*`, `spell_*`, `encounter_*`, `zone`, `bot`, `merc` and their globals) the script fails to load with `quest.data is for NPC scripts; <package> cannot use it`. A data quest in `global_player` would answer every player say in the zone, one in `global_npc` every NPC; nothing needs that today. `LuaParser::LoadScript` (`zone/lua_parser.cpp:1335`) records the package it is loading in a member (`loading_package_`), which `quest.data` reads; it is cleared when the load ends.

Pure data, a script that attached by its path:

```lua
-- say and trade are quest data qeynos2/Aenia_Ghenson (quest_data/qeynos2/Aenia_Ghenson.json)
quest.data("qeynos2/Aenia_Ghenson")
```

Data plus Lua, a converted Perl script (the header line stays, so the attach index is unchanged):

```lua
local P = require("hs_perl")
quest.data("eastkarana/Teloa", P.handlers({
	-- hooks named by rules: a condition hook returns true or false, an action hook does what it does
	escort_free = function(e) return eq.get_entity_list():GetMobByNpcTypeID(15044) ~= nil end,
}))
quest.npc({zone = "eastkarana", file = "Teloa"}, P.handlers({
	signal = function(e) ... end,
	waypoint_depart = function(e) ... end,
}))
```

Hooks of a script that requires `hs_perl` are wrapped with `P.handlers` (`zone/lua/hs_perl.lua:26-40`), as its other handlers are. The wrapper runs `P.begin(e, "npc")` before the hook and restores the interrupted event after, so a hook that uses `P.client()`, `P.qglobals(e)`, `P.val` or `plugin.*` sees this event's state. The converter and the editor's hook template always write the wrap for such scripts; `quest.data` itself does not wrap (a hand-written Lua script's hooks need nothing).

`quest.data` is not an attach kind (`kAttachKinds`, `common/database/script_store.cpp:206`), so the header reader skips it.

**Decision:** data never attaches on its own; a script in `quest_scripts` names it. There is one attach index (the script store), renaming or moving works as today, and the quest's Lua remainder is where a reader expects it. A new data-only quest needs a one-line script; the editor writes it.

**Decision:** a whole say handler, or a whole trade handler, is data or Lua. If the script's own table defines `say` and the data has say rules, the script fails to load with `say is quest data <name>; remove one` (raised by `QuestRegister` or by `quest.data`, whichever runs second). Interleaving data rules with Lua branches would need an order between them that no form can show. Logic inside one rule is a hook.

Hooks get the event table. Their names are checked when the script loads: a rule naming a hook the table lacks fails the load with the quest name and hook name. World cannot check this (hooks live in the script); the editor warns by reading the script's `quest.data(..., {name = function` literals.

## 4. The engine

**Decision:** the engine is Lua (`zone/lua/hs_quest_data.lua`), built into the zone with `embed.cmake` as `hs_perl` is (`zone/CMakeLists.txt:315`, `zone/lua/embed.cmake`) and preloaded as `hs_quest_data` (as `lua_quest_api_extra.cpp:221-227` preloads `hs_perl`). Reasons: `findi`, perlre, `quest.*`, `eq.*` and the hook calls are all Lua already, so the data runs through exactly the calls the scripts made; the test runner runs the same file unchanged; and nothing new needs binding. Speed is not a concern: a say or trade event runs a few table walks.

### 4.1 Lua side

```lua
local D = {}
D.quests = {}   -- name -> compiled table
D.staged = nil  -- name -> compiled table | false, from D.prepare, waiting for D.commit
D.attached = {} -- name -> weak-keyed set: env -> hooks
D.ours = setmetatable({}, {__mode = "k"}) -- handler closures the engine made

function D.attach(name, env, hooks)      -- quest.data; installs handlers, checks hooks
function D.prepare(changes)              -- {name = body | false}; loads every body; all or nothing; no swap
function D.commit()                      -- swaps the staged tables in and edits the attached envs (4.3)
function D.discard()                     -- drops the staged tables
function D.say(q, e, hooks)              -- 3.3
function D.trade(q, e, hooks)            -- 4.2
```

`D.say` returns nothing; errors propagate like any quest error (the parser logs them, `LuaParser` error handler) and the rest of that event's actions do not run, as in Lua today.

### 4.2 Trade

For each trade rule in order:

1. If `when = before`: the conditions. If one is false, go to the next rule; the hand-in is untouched. This is `if cond and check_handin(...)`.
2. `quest.handin(required)`, where `required` maps each item id (as a string) to its count and holds `platinum`, `gold`, `silver`, `copper` when not 0. That is `QuestManager::handin` (`zone/questmgr.cpp:4642`) and so `NPC::CheckHandin` (`zone/npc.cpp:4241`), the same function `item_lib.check_turn_in` and `plugin.check_handin` end in. The trade code has already started the hand-in bucket (`zone/trading.cpp:623-643`), so the money must match exactly, items come out of one bucket for the event, multi-quest and guildmaster tomes behave as they do today. If it fails, go to the next rule.
3. If `when = after`: the conditions. If one is false, go to the next rule; the items stay used up, exactly as `if check_handin(...) and cond` did.
4. The actions. If `stop`: no later rule.

After the rules: `return_items = always` calls `e.self:ReturnHandinItems(e.other)`.

**Decision:** keep both orders (`cond_when`). 51 `if` lines in 39 files test the hand-in first; turning them into condition-first rules would stop eating the items when the condition fails, which players would notice. `before` is the default because it is what a writer means.

### 4.3 Live changes in the zone

The zone keeps the compiled tables in the Lua state, per name, plus `g_quests_set` (the content set id its tables come from), `g_quests_seen` (the content version they are current at) and the set of loaded names.

**At the version message** (`ZoneContentFeed::HandleVersion`, `zone/zone_content_feed.cpp:168`), which calls `ZoneContentRegistry::Prepare` (content-registry.md 8.3). `Prepare` calls `hs::quests::data::Prepare(set_id, version, domains)` when bit 22 is set, when the version moved without names (the existing fallback, `zone_content_feed.cpp:195`, which ORs in `kEveryDomain`, `:51`, now including bit 22), or when the set changed:

1. Choose the read:
   - The set changed (`set_id != g_quests_set`), or the version went backwards (`version < g_quests_seen`), or the version moved without names: read **every loaded name**, `SELECT name, version, hash, deleted, body FROM hs_quest_published WHERE name IN (...)` in batches of 500. A loaded name that is not returned, or is returned with `deleted = 1`, is a deletion.
   - Otherwise: `WHERE version > g_quests_seen`, keeping the loaded names. A fresh set starts its versions again at 1 (`WriteJournal` rewrites every row at the new set's version), which is why the first case cannot use the version.
2. Check each body's hash (3.7).
3. Call `D.prepare` with all of them in one call. It loads every body. If any fails, it keeps nothing staged, and `Prepare` returns the error with the names.

On failure the registry drops its own prepared state too, the zone sends `ServerOP_HailstoneContentTaken` with `ok = 0` and the reason, and the zone stays entirely on its old version: items, spells, AAs and quests. `g_quests_seen` does not move, so the next version message retries.

**At the swap** (`ZoneContentRegistry::SwapIfPrepared`, right after `worldserver.Process()` in the zone loop, `zone/main.cpp:578`): after the registry's own swap and before the follow-ups, the feed notices and `Taken`, it calls `hs::quests::data::Swap()`, which calls `D.commit()`:

- The staged tables replace the old ones.
- For every environment attached to a changed name it sets or clears `event_say` and `event_trade` to match: a quest that gains its first trade rule starts taking hand-ins, one that loses all say rules stops answering. `LuaParser::HasQuestSub` looks the function up at call time (`zone/lua_parser.cpp:930`, `HasFunction` at `:1382`), so the trade code (`trading.cpp:623`) sees the change at the next trade. An environment whose script defines that handler in Lua keeps it, and the zone logs once that the data's rules are not used there.
- `g_quests_set` and `g_quests_seen` move to the new version.
- The Find window cache is dropped (section 10).

**Decision:** quest tables swap at the registry's swap point, not in `HandleVersion`. One apply can add item N and a rule that rewards N; the zone must start using both in the same tick, and a failure to prepare either must leave both old. One content version per zone, as the plan's "swap at a tick boundary" needs.

**Decision:** the engine edits the attached environments instead of reloading scripts. A data change then needs no `#reloadquests`, keeps every timer and NPC state, and still lets handlers come and go.

**At script load (boot and `#rq`).** When a load pass runs its first `quest.data`, C++ reads in one query every published quest the zone's scripts name, using `quest_scripts.data_name` (section 10, built in slice 6):

```sql
SELECT p.name, p.version, p.hash, p.deleted, p.body
FROM hs_quest_published p JOIN quest_scripts s ON s.data_name = p.name
WHERE p.deleted = 0 AND (s.path LIKE '<zone short name>/%' OR s.path LIKE 'global/%')
```

A name not in that batch (a script attached from another folder by NPC type id) is read alone (`LoadOne`). A name that is not published attaches nothing and logs `quest data <name> is not published`; it stays attached, so a later apply that publishes it switches it on (that apply's `Prepare` reads it because it is a loaded name). Rows read at load are current at the zone's `g_version`; if an apply committed in between, the next version message reads them again, which is harmless.

**Decision:** in step 4 these reads run on the zone thread: one indexed query at boot or `#rq`, one per content version (only changed rows), single-row reads only for scripts outside the zone's folder. The plan's threading model puts slow work on async calls; these are small and bounded, the registry's `Prepare` runs at the same moment, and a zone process has one zone. Step 5 changes this (risk 11).

### 4.4 C++ side

- `zone/quest_data.{h,cpp}`, namespace `hs::quests::data`:
  - `int QuestData(lua_State* L)`: `quest.data`, registered beside the attach kinds in `lua_register_quest_api_raw` (`zone/lua_quest_api_extra.cpp:195`). Checks the package (3.8). Add-on sandboxes do not get it (they have no `package`; add-on quests are not in the content DB).
  - `bool LoadBatch(const std::string& zone, std::string& error)` and `bool LoadOne(const std::string& name, ...)`: the reads at script load (4.3).
  - `bool Prepare(uint64 set_id, uint32 version, uint32 domains, std::string& error)` and `void Swap()`: 4.3, called by `ZoneContentRegistry::Prepare` and `SwapIfPrepared`.
- `QuestRegister` (`lua_quest_api_extra.cpp:150`) refuses to overwrite a handler that is in `D.ours` (3.8).
- `LuaParser::LoadScript` (`zone/lua_parser.cpp:1335`) sets and clears `loading_package_`.
- GM command `#questdata` (target an NPC): the quest data its script uses, the published version, rule counts, and `#questdata trace on|off`, which tells the GM which rule fired or why none did (keyword, condition n, hand-in). Status 80 (the `#reloadquests` level), configurable as every command is.

## 5. Publishing

**Decision:** quest data is published by the registry's apply, as a server-only domain of the same journal, not by a separate command. One `#content apply` (or one hs-control publish) validates every changed table (spells, items, strings, quests) and applies all of it or none; a content version names one consistent state of all content, which step 5's seamless moves carry; and the journal, history, undo, check and swap already exist in that design.

### 5.1 The domain number

Domain **22**. content-registry.md section 5 gives 16 to items, 17 to spell server data and 18-21 to the AA tables.

**Decision:** one domain table in `common/content_feed.h`, which every step 4 document cites instead of its own numbers. It is built by hailstone-native.md slice N1 (before Q5), and step4-plan.md is the list of record:

```cpp
// fed to clients (common/hailstone_protocol.h:63-67 has the same values for 1-5; N1 adds 6 and 7 there)
constexpr uint8 kDomainStrings = 1, kDomainSpells = 2, kDomainBaseData = 3, kDomainSkillCaps = 4, kDomainZones = 5,
                kDomainPolicy = 6, kDomainKitCategories = 7;          // 8-15 free for fed domains
// server-only from here
constexpr uint8 kFirstServerDomain = 16;
constexpr uint8 kDomainItems = 16, kDomainSpellServer = 17, kDomainAaAbility = 18, kDomainAaRank = 19,
                kDomainAaRankEffect = 20, kDomainAaRankPrereq = 21, kDomainQuests = 22,
                kDomainKits = 23, kDomainPolicyServer = 24;           // 25-31 free
constexpr bool ServerOnly(uint8 d) { return d >= kFirstServerDomain; }
```

`DomainName(22)` is `quest` (singular, as N1 built it). `DomainBit` stays 32-bit (`content_feed.h:73`, `1u << d`); bit 22 fits. content-registry.md section 5 points at this table.

### 5.2 Domain handlers: one publish code for world and hs-control

World's apply (`hs::content::Applier`, content-registry.md 8.1) and hs-control's publish (management.md, "Publishing", steps 7-8, which runs the same `RunApply` with kind `publish`) both run read, plan, validate and write. The quest steps must be the same code in both, so they hang off a small interface in `common/content_domains.{h,cpp}`. The interface is built by hailstone-native.md slice N1 (its domains 6, 7, 23 and 24 use it too); Q5 only registers domain 22:

```cpp
namespace hs::content {
struct ApplyContext {            // one apply or publish; lives until it commits or fails
	Database& db;                // the worker's own connection, inside its consistent snapshot / transaction
	const State& journal;        // what is applied now
	const State& next;           // after Plan
	const Changes& changes;
	uint32 version;              // the version being written
	std::vector<std::string> errors, warnings;
};
struct DomainHandler {
	uint8 domain;
	bool (*read)(Database&, Rows& rows, std::string& error);       // reading only: drafts -> rows
	void (*validate)(ApplyContext&);                               // after Plan; errors refuse the apply
	bool (*write)(ApplyContext&, std::string& error);              // in the journal's transaction
	bool (*restore)(Database&, const std::string& key, const std::string* row_data, std::string& error); // undo
	void (*status)(Database&, const State& journal, std::string& out);
};
void RegisterDomainHandler(const DomainHandler&);
}
```

`common/quest_data_domain.cpp` registers the handler for domain 22. Items, spells and AAs can use the same interface; the registry design may keep its own calls for them.

### 5.3 The steps

On the apply worker, with its own `Database` and `START TRANSACTION WITH CONSISTENT SNAPSHOT` for the reads (content-registry.md section 4 and 8.1):

1. **Read** (`read`, called from `ReadSource`, `common/content_feed.cpp:972`): `hs::quests::data::ReadDrafts` reads the five draft tables, builds each quest's canonical JSON (3.2) and returns one `Row{22, name, hashed = true, hash = FNV-1a(json)}` per quest, with no payload in the feed's state (the registry's `Row.hashed`). The JSON documents stay in an apply-local map for steps 3-4. It fails only on a database error. **It never compiles or validates.**
2. **Plan**: the feed's `Plan` (`:370`) as for every domain.
3. **Validate** (`validate`), in the registry's validation step after `Plan` (content-registry.md 8.1 step 3): compile every quest and run section 6. Errors stop the apply with nothing written (up to 50 lines and 3,000 bytes in the GM's answer, all of them in the world log: `quest qeynos/Captain_Tillin trade rule 2 action 3: item 999999999 does not exist`). References are checked against the next state of the other domains (an item this apply deletes counts as missing).
4. **Write** (`write`), in `WriteJournal`'s one transaction (`:847`), after the journal rows and with `hs_content_versions` and `hs_content_history`:
   - Reconcile `hs_quest_published` with the plan: read `(name, json_hash, deleted)` for all rows, and upsert or tombstone every name whose row is missing or differs from the planned quest. Not only the names in `changes.keys`: a truncated, restored or hand-edited published table, or a content DB rebuilt from git while `hs_content_feed` survived, is repaired by the next apply. An upsert writes `version`, `json_hash`, `hash`, `has_say`, `has_trade`, `hooks`, `body`; a tombstone sets `deleted = 1` and empties `body`.
   - On a fresh set (`changes.fresh`) every row is rewritten at the new version.
   - When the reconcile finds differences but the journal does not, the apply still makes a new version (`Plan`'s `force_bump` option, built in content-registry.md R3a for this and for hs-control's publishes), with bit 22 in its mask, so zones hear of it. The reconcile's read happens in step 1 (read phase), so `Plan` knows before it runs whether to bump.
   - History: for each changed quest key, `hs_content_history.row_data` is the zlib of its canonical JSON; a deleted quest gets `op = 2` and NULL.
5. **Swap** in the zones (4.3).

Failure paths:

- A validation failure at world boot happens after `ReadSource` succeeded, so `Feed::Apply`'s `fail` (`common/content_feed.cpp:1072-1108`) takes the `Restore` path (`have_journal && have_source`): clients keep getting the last applied version of strings, spells, base data and skill caps. Only a database error in `read` leaves `have_source` false, as a failed DB read does today. **Decision:** `read` never fails on content, because a failure there switches the client feed off at boot.
- `Restore` (`:426`) treats server-only rows by the rule all four designs agreed (built in N1): a row whose source hash still equals the journal's is served, a changed one is withheld, and `MarkResend` never marks a server-only row, since clients never get them. For quests nothing reads the served state: the zones keep reading `hs_quest_published`, which holds the last applied state.
- `BuildBody` (`:520`) and `BodySize` (`:116`) skip server-only rows (N1). A version that changed only quests gives clients an empty delta (40-byte header plus a 32-byte body).

World (`world/world_content_feed.cpp`): no quest-specific code. `VersionPacket` (`:39`) sends the changed-domain mask, which now can hold bit 22. No servertalk struct changes for quests (`common/servertalk.h:816-826`).

### 5.4 Commands

All are the registry's (content-registry.md section 4):

- `#content apply [note]`: the answer counts quests: `Applied version 42: 3 quests changed, 0 spells, ...`.
- `#content check`: runs steps 1-3 and reports, quests included. Writes nothing.
- `#content status`: adds published quest count and **drift**: names whose `hs_quest_published.json_hash` or `deleted` differs from the journal's row for domain 22 (or is missing). Drift is repaired by the next apply (5.3 step 4); status says so.
- `#content undo`, `#content rollback <version>`, `#content history 22 <name>`: section 5.5.

`world quest-data:check [NAME ...]` stays as well: it runs without a world process or a GM, on one quest or a few, and is what the editor's "check" button and CI on the git tree call. It runs the same `validate` code. **Decision:** keep both: `#content check` answers "what would this apply do", `quest-data:check` answers "is this quest valid" with no apply in sight.

### 5.5 History, undo and rollback

The registry's rollback (content-registry.md section 11) writes the source rows of every changed key back as they were at version V, in one transaction, then runs the normal apply in that transaction. For domain 22 the "source row" is the quest's canonical JSON from `hs_content_history.row_data`, and writing it back is the handler's `restore`: `hs::quests::data::WriteDraft(db, json)` deletes the quest's rows in the five tables and inserts them from the JSON (new internal ids), or `DeleteDraft(db, name)` when the quest did not exist at V. The apply that follows compiles and validates it like any edit; if the old quest is invalid now (an item it gives was deleted since), the rollback is refused with the reason.

The first apply that journals domain 22 writes every quest's JSON to history (the registry's baseline), so `#content undo` works from the first apply on. Git (`quests:import` of an older commit, then apply) remains a second way back.

### 5.6 Timing

Compiling about 3,100 quests runs on the apply worker, so world's main loop is not stalled. Slice 5 measures it and reports it in `#content status`. If it is long, compile only quests whose JSON hash changed and reuse the compiled body from `hs_quest_published` for the rest (the reconcile compares hashes first).

## 6. Validation

All of it is the domain handler's `validate` (5.3 step 3), also run by `world quest-data:check`. Errors refuse the whole apply; warnings are reported and do not.

Errors:

- Structure: name syntax and length; `seq` unique per parent; `event`, `match`, `kind`, `form`, `op`, `cond_when` known; every required argument present, of the right type and range; no unknown argument.
- Limits: at most 256 rules per event, 32 keywords per rule, **4 hand-in item rows per rule** (an NPC trade has 4 slots: `TRADE_NPC_SIZE = 4`, `common/patches/rof2_limits.h:105`), 64 actions and 16 conditions per rule; keyword 1-255 bytes; money and exp from 0 to 2,147,483,647; faction value from -2,000 to 2,000; counts at least 1.
- Reply length, counted with each token at its maximum (3.6), before saylink injection: **999 bytes** for `say`, `quest_say`, `emote`, `quest_emote`, `shout` and `me` (`Mob::Say`, `Emote` and `Shout` format into `char buf[1000]`, `zone/mob.cpp:5012`, `:5121`, `:5134`; the `quest` forms are held to the same limit); **4,095 bytes** for `message` (`Client::Message` formats into 4,096, `zone/client.cpp:1787`). Longer text would be cut silently.
- References, against the content tables in the same snapshot as they will be after this apply: items (`items`), factions (`faction_list`), spells (`spells_new`, and at most 45,000, the client's limit), tasks (`tasks`), NPC types (`npc_types`), class 1-16. An item or spell that the registry has retired (content-registry.md 6.5) counts as missing for a reward or a cast. In the other direction, quest data is on the registry's list of content that blocks retiring an item or spell it names.
- Templates parse (3.6). `pattern` keywords compile as Lua patterns (world checks the pattern syntax with the same rules as `lstrlib`); `regex` keywords compile with perlre.
- A trade rule with neither items nor money.

**Decision:** perlre's translation of Perl spellings and its compile cache move from `zone/lua_regex.cpp:13-60` to `common/perl_regex.{h,cpp}`, so world validates a regex with the code the zone runs. Moving it fixes two things on the way: the cache (today a function-static `std::unordered_map` with no lock and no limit, `zone/lua_regex.cpp:42`) becomes `thread_local` and is cleared when it holds 256 patterns, so world's worker, the zone thread and step 5's zone threads never share it; and text longer than 2,048 bytes matches no regex (libstdc++ `std::regex` recurses in proportion to the input on patterns like `(.*)`, and the input is what players type). The cap applies to `P.m` too; it is far above what a client's say can carry, which slice 2 confirms against the RoF2 chat limit.

Warnings:

- A `[bracket]` or `{link:}` phrase that no say rule of the quest matches.
- A say rule that can never fire (an earlier rule with `stop` has the same keywords and no conditions).
- A trade rule whose non-stackable items (`items.stacksize <= 1`) sum to more than 4: it can never fire.
- A quest that no script references (from `quest_scripts.data_name`).

## 7. Converting today's Lua quests: `utils/quests/convert/lua2data.py`

```sh
# report only: what would convert, and why the rest would not
utils/quests/convert/lua2data.py ROOT [SCRIPT.lua ...] --report
# write quest_data/<name>.json and the rewritten scripts, then keep only what the runner proves the same
utils/quests/convert/lua2data.py ROOT [SCRIPT.lua ...] --write
```

`ROOT` is a quests folder (an export). Pipeline per script:

1. Tokenise and parse with a small Lua-subset parser: `function event_x(e)`, `quest.<kind>(target, [P.handlers(]{ x = function(e) ... end, ... }[)])`, `if / elseif / else / end`, `local item_lib = require("items")`, calls, string literals and `..`, numbers, table constructors. Anything else inside a say or trade handler makes that handler Lua.
   **Decision:** a hand-written parser for the subset, in Python with no third-party package, as `pl2lua.py` is. The two code styles in the tree are regular, and anything unrecognised safely stays Lua.
2. Recognise each say and trade handler as rules (the patterns below). One unrecognised statement keeps the whole handler in Lua.
3. Write `quest_data/<name>.json` and rewrite the script: remove the converted handlers, add `quest.data(name)`. When the converter makes hooks (v1 makes none) and the script requires `hs_perl`, it writes `quest.data(name, P.handlers({...}))` (3.8). Comments that were inside a converted handler go into the rule's `note` or the quest's `notes`. A script left with no handlers and no top-level code becomes the one-line stub.
4. Run `qtest.py diff` (section 8) on the original and the rewritten script. A script whose traces differ in any case is put back as it was and reported.

What it recognises:

| Lua | Data |
|---|---|
| `e.message:findi("w")` (with or without `~= nil`), joined by `or` | keyword, `contains` (or `pattern` when `w` has pattern characters) |
| `P.m(e.message, [[rx]], "i")` | keyword, `regex` |
| `if/elseif` chain of keyword tests | rules with `stop = true`; a final `else` is a rule without keywords |
| a run of `if` keyword tests | rules with `stop = false` |
| `item_lib.check_turn_in(e.trade, {item1 = a, ..., platinum = n})` | hand-in items and money |
| `P.t(plugin.check_handin(P.itemcount(e), a, n, b, m))` | hand-in items (counts summed per id); several joined by `and` stay Lua (section 11.3) |
| `if cond and HANDIN` | rule with `cond_when = before` |
| `if HANDIN and cond` | rule with `cond_when = after` (the hand-in runs first and eats the items even when `cond` is false, 4.2) |
| `P.n(quest.faction_level()) <op> N`; `e.other:GetFaction(e.self) <op> N`, also through `local fac = ...` | `faction`, form `quest` / `client` |
| `e.other:GetLevel()`, `GetClass()`, `GetClassName() == "X"`, `GetRace()`, `GetDeity()`, `GetGM()` compared with a literal | `level`, `class`, `race`, `deity`, `gm` |
| `P.qglobals(e)["x"]` / `qglobals["x"]` compared with a literal, or `~= nil` | `qglobal` |
| `e.other:IsTaskActivityActive(t, a)`, `P.t(quest.istaskactivityactive(t, a))`, `HasSpellScribed(s)` | `task_activity`, `spell_scribed` |
| `e.self:Say(T)`, `quest.say(T)`, `Emote`, `quest.emote`, `Shout`, `e.other:Message(c, T)`, `quest.me(T)`, T a literal, `..` of literals and the 3.6 calls, or `string.format` with `%s` and those calls | `say` with its form |
| `SummonItem(n[, c])`, `quest.summonitem(n[, c])`, `quest.summonitem(P.n(quest.ChooseRandom(...)))` | `item`, `item_random` |
| `AddEXP(n)`, `quest.exp(n)`, `Ding()`, `quest.ding()`, `SendSound()` | `exp`, `ding` |
| `GiveCash(...)`, `quest.givecash(...)`, `Faction(...)`, `quest.faction(...)`, `QuestReward(e.self, {...})` | `cash`, `faction`, `quest_reward` with their forms |
| `GiveCash(math.random(a), math.random(b), ...)`, `quest.givecash(math.random(a), ...)`, literal maxima | `cash_random` with its form |
| `quest.setglobal/targlobal/delglobal`, `SetBucket/DeleteBucket`, `AssignTask/UpdateTaskActivity`, `eq.signal`, `quest.signalwith`, `eq.depop[_with_timer]`, `quest.depop[_withtimer]`, `eq.spawn2/unique_spawn`, `eq.set_timer`/`quest.settimer` with literal arguments | the matching action |
| `item_lib.return_items(e.self, e.other, e.trade)` / `e.self:ReturnHandinItems(e.other)` at the end of trade | `return_items = always` |
| `plugin.return_items(P.itemcount(e))`, `plugin.returnUnusedItems()` at the end | `return_items = rule` |
| `P.qglobals(e)["x"] = nil` after `quest.delglobal("x")` | nothing (it only clears the event's own copy) |

Not converted (the handler stays Lua): reads of a bare global (in converted Perl, `P.n(FindTomer)` was Perl's exported qglobal scalar `$FindTomer`; see risk 9), `plugin.try_tome_handins` (until the owner decides, open question 5), random speech, loops, locals other than the ones above, the nested `if HANDIN then if cond` (the hand-in is used up, and the inner `else` branch can do something else; a rule cannot express that branch), conditions mixed between hand-ins (`if HANDIN and cond and HANDIN`), `and`-joined keywords, and anything that reads the result of a call it does not know.

Expected first result, from the measurement in section 1: about 2,600 scripts entirely data, about 500 more with say and trade as data, so roughly 3,100 of the 4,545 scripts that talk or take hand-ins. `qeynos/Captain_Tillin.lua` converts entirely except `event_signal`, which stays Lua (`cash_random` and `spawn` cover its 18815 and 18912 rules).

## 8. Test runner support

Changes in `utils/quests/runner/`:

- `main.cpp`: links `common/quest_data_compile.cpp` (the compiler without the reference checks, which need a database) and registers `hs_quest_compile(json_text) -> body | nil, errors`.
- `runner.lua`: defines `quest.data(name, hooks)` for the script being run: reads `ROOT/quest_data/<name>.json`, compiles it with `hs_quest_compile`, and calls `require("hs_quest_data").attach(name, env, hooks)` (the zone's engine, found through the existing `zone/lua` path at `runner.lua:433`). The env is the one `runner.lua` makes for the script (`:513`). `quest.handin` is already mocked by the runner's `CheckHandin` model (`runner.lua:198`, `:391`). `math.random` is already deterministic (`:423-427`).
- `qtest.py`:
  - `data_cases(doc)`: cases from a quest's data: each keyword as written and inside a sentence (`"I want to <kw> now"`), a text matching nothing; each hand-in exactly, with an extra item, with extra money, with one item short; for each condition the values on both sides of its boundary (faction levels 1, the bound, the bound + 1, 9 and none; levels; class; qglobal set, unset, equal, other); for each `cond_when = after` rule, its hand-in with the condition false. A case sets the mock's state (faction, level, class, race, qglobals, buckets) explicitly.
  - `record-lua ROOT [SCRIPT...]`: records traces from the current Lua into `.tests/<script>.json` where none exist (the 4,183 hand-written Lua quests have none; the Perl-converted ones keep theirs). Records carry `"source": "lua"`.
  - `diff BEFORE AFTER [SCRIPT...]`: runs the union of `lua_cases` (from BEFORE's script, `qtest.py:182`) and `data_cases` (from AFTER's data) on **both** folders, with the same mock state per case on both sides, and compares traces with the existing normalisation (`qtest.py:260`). So every data-derived boundary case also runs against the old Lua; a condition-order change (the hand-in eaten or not) shows as a difference in the hand-in trace. This is what `lua2data.py --write` runs.
  - `check` works unchanged on converted scripts, so the 3,704 traces recorded from Perl check the data form too.

**Decision:** converted quests are proven by a differential run (old Lua and new data on the same cases, including cases made from the data), not only by recorded traces. Recorded traces only cover the cases the old script's text suggested; the data adds boundary cases for every condition and hand-in.

## 9. Editors (management system)

The editors are the management slice's; this is the contract they build on. They are built (management.md slice M9, "Built (M9)", with what differs: hs-control answers the schema and the check itself, `GET quest-data/schema` and `POST quest-data/check`; conflicts are two-way; the test runner puts a draft's documents in its overlay).

- **Form model:** the canonical JSON document of 3.2. One quest is one form.
- **Change set row:** one quest is one row of a change set (management.md `hs_change_set_rows`): `table_name = 'hs_quest'`, `row_key = {"name":"qeynos/Captain_Tillin"}`, `new_row` and `base_row` the canonical JSON (NULL for delete / insert), `base_hash` the SHA-256 of the canonical JSON as read. hs-control's descriptor for `hs_quest` is a **document descriptor** (the `document` hooks of management.md's `TableInfo`, built in M6; Q9 fills them for `hs_quest`): instead of writing columns, its writer calls `hs::quests::data::WriteDraft(db, json)` or `DeleteDraft(db, name)` (`common/quest_data_store.*`), which rewrite the five tables for that quest in the publish transaction. Its hash reader builds the canonical JSON with `SELECT ... FOR UPDATE` on the quest's `hs_quest` row (the child rows are only written by the same functions, under that lock).
- **Publish:** hs-control's publish (management.md "Publishing") runs the registered domain handlers (5.2) for validation and for the `hs_quest_published` write, inside its transaction. World's apply runs the same handlers. Neither has its own quest code.
- **Audit:** every write of a draft outside a publish goes through `common/hs_audit` (management.md) in the same transaction: action `quest_data.put`, `quest_data.delete` or `quest_data.import`, with before and after canonical JSON. A publish's audit rows (management.md) carry the same JSON for each quest row. `#content apply` reports through the registry's audit sink, with the changed quest names.
- **Kind registry:** one table in C++ (`common/quest_data_kinds.cpp`) lists every condition and action kind: its arguments, types, ranges, references (`item`, `faction`, `spell`, `task`, `npc_type`) and forms, with labels. `world quest-data:schema` prints it as JSON Schema; the GUI draws the forms from it, and the compiler validates with the same table. Adding a kind is one entry plus its engine function.
- **Conversation editor:** the say rules as an ordered list; keywords as chips (`contains` by default, `pattern`/`regex` under "advanced"); conditions and actions as typed rows with pickers for items, factions, spells and tasks; a reply editor with token buttons, a preview that shows links and a byte counter against the limit of its form (section 6); the dead-link warnings; a graph of which reply links to which rule.
- **Turn-in editor:** the trade rules: up to 4 item rows, money, "check conditions before / after the hand-in", conditions, rewards; `stop`; the quest's `return_items`.
- **Lua remainder:** a link to the script (the quest's other handlers and hooks) in the script editor, and the list of hooks the rules use, with missing ones flagged.
- **Actions:** check (`quest-data:check`), test (export this quest and its script to a temporary folder and run `qtest.py check` and the data cases), publish (a change set), history (`#content history 22 <name>` and `git log quest_data/<name>.json`), revert (management.md revert, or `#content rollback`).
- Until hs-control's API exists, the same operations are world CLI commands, which the API will call:

```sh
./bin/world quest-data:check [NAME ...]          # compile and validate drafts; print errors and warnings
./bin/world quest-data:show NAME                  # print the compiled form
./bin/world quest-data:get NAME                   # print the canonical JSON and its base_hash
./bin/world quest-data:put FILE --base=HASH [--by=NAME]  # write a draft from JSON (structure validated);
                                                  # refused when the quest's hash is not HASH; writes an audit row
./bin/world quest-data:schema                     # the kind registry as JSON Schema
```

`quest-data:put` and `DeleteDraft` take the publish lock (`GET_LOCK('hs_content_publish', 10)`, management.md) so a draft is never written during a publish's read.

## 10. The Find window's quest NPCs

The native answer to 0x1436/0x1437 is designed in [hailstone-native.md](hailstone-native.md) section 3: a `handlers` mask per script in `quest_scripts` (1 trade, 2 say) from a static scan, and `QuestNpcs::Build()` in the zone. Quest data adds one input to that scan:

- `ScriptStore::Handlers(body)` (hailstone-native.md N5) also finds `quest.data("NAME"` and records NAME for the script in `quest_scripts.data_name VARCHAR(64) NULL, KEY`, filled in the same pass as `attach` and `handlers`. The column is built in Q6 (the zone's batch load uses it, 4.3); this section only uses it. Like `handlers` it is added by `ScriptStore::EnsureTable` (`ADD COLUMN IF NOT EXISTS`), not by a custom migration, because the script store owns that table. NULL is a valid value (no `quest.data` call), so when `EnsureTable` adds the column it also sets every `handlers` to NULL: N5's stale rule (`handlers IS NULL`) then rescans each script once and fills both. hs-control's publish sets both columns for the scripts it writes (management.md, "Publishing" step 9), and both are server-maintained columns there.
- `QuestNpcs::Build()` ORs in `has_trade` (1) and `has_say` (2) of `hs_quest_published` for that name.
- The cache is dropped in `hs::quests::data::Swap()` (4.3), the same point at which the zone starts running the new rules.

No packet or client change. Slice 10 below is this hook, built after hailstone-native.md's quest NPC slice (N5).

## 11. Slices

Each slice builds and passes its tests on its own, in this order. In step4-plan.md they are `Q1` to `Q10`. Any table this design adds is made by its owner when missing (`quest_data_store`, `ScriptStore::EnsureTable`), not by a custom migration (the step 4 rule in step4-plan.md).

| # | Slice | Needs | Files | Tests |
|---|---|---|---|---|
| 1 | Draft tables; canonical JSON; `WriteDraft`/`DeleteDraft`; git export and import of `quest_data/` in one transaction | | `common/quest_data_store.{h,cpp}`, `common/database/script_store.cpp` (skip `quest_data/`, call the data store in the same transaction), `world/world_server_cli.cpp:44` | `tests/quest_data_store_test.h`: JSON to rows to JSON byte-identical; canonical ordering; `WriteDraft` twice gives the same JSON; a bad file fails the whole import and changes nothing (scripts included); export deletes JSON for removed quests |
| 2 | Compiler and validation, kind registry, CLI `quest-data:check/show/schema/get` | | `common/quest_data_compile.{h,cpp}` (no DB), `common/quest_data_kinds.{h,cpp}`, `common/quest_data_refs.cpp` (reference checks, DB), `common/perl_regex.{h,cpp}` (moved from `zone/lua_regex.cpp`, thread-local capped cache, input cap) | `tests/quest_data_compile_test.h`: golden compiled text for a set of drafts; one test per error and warning in section 6 (4 hand-in rows; 5 refused; 5 non-stackable warned; a 1,000-byte say refused, a 1,000-byte message accepted); template parser and token lengths; `%q` escaping of hostile text (`]]`, `\0`, line ends); the compiled text loads with an empty env. `tests/perl_regex_test.h`: two threads compiling at once; cache cap; long input |
| 3 | Engine and runner support | 2 (the runner links the compiler) | `zone/lua/hs_quest_data.lua`, `zone/CMakeLists.txt` (embed), `utils/quests/runner/{main.cpp,runner.lua,qtest.py,CMakeLists.txt}` | `tests/quest_data_engine_test.h` (bare Lua state, mocks of `e`, `quest.handin`): contains vs pattern vs regex; `stop`; keyword-less rule; conditions in order with short cut; faction nil as 0; `cond_when` before (items kept when false) and after (items eaten when false); exact money; `cash_random`; `return_items`; templates; hooks; a hook wrapped with `P.handlers` that reads `P.qglobals(e)` sees the current event's qglobals, and the interrupted event's state is back after; `D.prepare` all or none, `D.commit`, `D.discard`; handlers added and removed in an env; a Lua-defined say is kept. Runner: hand-made `quest_data` fixtures in `utils/quests/runner/fixtures/` run with `qtest.py smoke` |
| 4 | Converter, report mode, and `qtest.py diff` / `record-lua` | 3 | `utils/quests/convert/lua2data.py`, `utils/quests/convert/tests/` | Fixtures: one script per row of the table in section 7, and one per refusal; a `HANDIN and cond` fixture whose data-case with the condition false runs on both sides; `lua2data.py --report` on the test server tree prints the numbers; `--write` on a copy, then `qtest.py diff` shows 0 differences for every kept script; Tillin converts with only `event_signal` left |
| 5 | Publishing: domain 22, handlers, reconcile, status | 2; hailstone-native.md N1; content-registry.md R3b (and so R3a) | `common/quest_data_domain.cpp` (registers the domain-22 `DomainHandler`; the domain table and `common/content_domains` are N1's), `zone/gm_commands/content.cpp` (usage text), `docs/server/content-feed.md` | `tests/content_feed_test.h`: domain 22 rows are hashed, planned and journalled but never in `BuildBody` or `BodySize`; a version changing only quests gives an empty delta; the published write is in the journal's transaction (a failure leaves both unchanged); a fresh set rewrites the published table; an invalid quest fails the apply and changes nothing; **an invalid quest at boot still serves the last applied version to clients** (feed Active, version unchanged); a truncated `hs_quest_published` is rebuilt by the next apply with no draft change and the version moves; a hand-edited row is repaired; `#content status` reports the drift before. Timing of an apply with all converted quests, in the slice's notes |
| 6 | Zone: `quest.data` (NPC packages only), `quest_scripts.data_name`, batch load, `Prepare`/`Swap` at the registry's swap point, `#questdata` | 3, 5; content-registry.md R3c; hailstone-native.md N5 | `zone/quest_data.{h,cpp}`, `zone/lua_quest_api_extra.cpp`, `zone/lua_parser.cpp` (`loading_package_`), `zone/zone_content_registry.cpp` (registers the prepare/swap pair of its 8.3; `kEveryDomain` already covers 22 from N1), `common/database/script_store.{h,cpp}` (`data_name`), `zone/gm_commands/questdata.cpp` | `tests/quest_data_zone_test.h` against the real binding (`tests/lua_runtime_test.h` style): `quest.data` in a `global_player` package fails with the message; `Prepare` with a new set id rereads every loaded name and treats missing ones as deleted; a lower version does the same; a corrupt body (hash mismatch) fails `Prepare`, nothing swaps, `Taken` says `ok = 0`; an apply adding an item and a rule rewarding it swaps both in one tick. `tests/script_store_test.h`: `quest.data("x")` found, a computed name ignored. Live test below |
| 7 | History, undo, rollback for quests | 5; content-registry.md R6 | `common/quest_data_domain.cpp` (`restore`, history JSON) | `tests/content_registry_test.h` cases for domain 22: history holds the canonical JSON; rollback restores a changed and a deleted quest; a rollback to a quest naming a since-deleted item is refused. Live: `data_undo.quest` below. **Built** (11.6; the cases are in `tests/content_history_test.h`) |
| 8 | Bulk conversion of the test server's quests, by zone, in batches | 4, 6; 10 (and so hailstone-native.md N5), recommended for open question 4 | the quests repository (as built: hs-control's `quests-git`, not the stock clone `runtime/quests`; 11.7), one commit per batch with its report | Every batch: `qtest.py diff` 0 differences, `qtest.py check` still passes the Perl-recorded traces, `quest-data:check` clean; then `quests:import`, `#content apply`, `#reload quest global`, and the smoke quests |
| 9 | Editor contract: `quest-data:put` with `base_hash` and audit, document descriptor for hs-control, schema stable | 1, 5; management.md M2 (audit) and M6 (descriptors with `document` hooks) | `world/world_server_cli.cpp`, `common/quest_data_store.cpp`, `hs-control` descriptor | CLI tests: stale `base_hash` refused; `put` then `check` then `get` round trip; `put` writes one audit row with before and after JSON in its transaction (a failed put writes neither); a change set holding a quest and an item publishes both or neither |
| 10 | Find window flags from quest data (section 10) | 6; hailstone-native.md N5 | `zone/hailstone_quest_npcs.cpp` | live: hailstone-native.md's `expect-quest-npc Captain_Tillin 3` with Tillin converted by `lua2data.py` |

### Slice 1 as built

`common/quest_data_store.{h,cpp}` (`hs::quests::data`), `common/database/script_store.cpp` (`ReadFolder`/`WriteFolder`, the two database-free halves of import and export), `world/cli/cli_quests.cpp` (report lines), `tests/quest_data_store_test.h`. Points the design left open, and small deviations:

- **Six draft tables**, not five: `hs_quest` plus its five child tables as listed in 3.1. Child tables have foreign keys with `ON DELETE CASCADE`; `WriteDraft` and `DeleteDraft` still delete child rows explicitly, so they do not depend on the cascade. `notes` is `TEXT NOT NULL DEFAULT ''`. Tables are `utf8mb4_bin` (names are case-sensitive keys, text comes back byte for byte).
- **Canonical JSON details** (3.2): hand-in `items` have no `seq` (their key is the item id), so they are written sorted by item id; a rule's `note` is written only when not empty, after `stop` (and `conditions_when`); a number with no fraction is written as an integer (`4.0` is `4`), other numbers in their shortest exact form. The arguments of a condition or action follow one fixed key list for every kind (`ArgKeyOrder()`: `not, form, name, key, op, level, class, race, deity, task, activity, count, spell, npc_type, signal, grid, x, y, z, heading, delay, item, items, charges, faction, value, temp, options, duration, expires, npc, char, zone, amount, copper, silver, gold, platinum, exp, seconds, color, text`), then any other key by byte order, nested objects the same way. This reproduces 3.2's example and needs no kind registry, so the canonical bytes do not change when slice 2 adds kinds. The `args` column holds the same order in compact form (no spaces).
- **What slice 1 checks** is structure only: strict JSON (no duplicate keys, comments or trailing data; valid UTF-8; finite numbers), known keys, types, enum values, `format` 1, the name rule (plus: no part but the last may end in `.json`, since the folder `quest_data/a.json/` of quest `a.json/b` would be the file of quest `a`), and the sizes the columns hold (keyword, note 255 characters, title 128, notes 65,535 bytes, a condition's or action's canonical `args` 65,535 bytes, item ids and money 32-bit, counts 1-65,535, at most 255 keywords and conditions per rule, kind names `[a-z][a-z0-9_]*` up to 24). Kinds, arguments, the section 6 limits and references are slice 2's.
- **Import** reads and checks the whole folder (scripts and `quest_data/`) before its first database statement, then writes scripts and drafts in one strict transaction (`TransactionBeginStrict`, as the content feed's journal), holding `GET_LOCK('hs_content_publish', 10)`. Its reads (the scripts' checksums, the current drafts) run inside that transaction too. A failed statement or a lost connection latches the failure and stops every later statement, so a reconnect can never commit the rest of the import one statement at a time; the first statement in the transaction checks the session still holds the lock (`IS_USED_LOCK(...) = CONNECTION_ID()`). **Export** reads `quest_scripts` and the six draft tables in one read-only REPEATABLE READ snapshot (strict as well), so an import, publish or restore committing meanwhile cannot give a folder that never existed. `ReadDrafts` and `GetDraft` without `for_update` read six tables: their callers run them inside a transaction. Any file in `quest_data/` that is not `<valid name>.json`, or whose document's `name` is not its path, refuses the import. Only drafts whose canonical JSON differs are rewritten (`updated_by = 'import'`). Scripts stored under `quest_data/` by an older build are removed by the import and skipped (with a warning) by the export. `WriteDraft`/`DeleteDraft` take no lock and start no transaction: their callers (import, the publish, `restore`, `quest-data:put` in slice 9) do.
- **Connection:** `quest_scripts` and the draft tables are written and read through `content_db` (`quests:import`/`quests:export`, and the zone's script store), as 3.1 says. Before this, `quest_scripts` went through the player connection `database`. On a server without `ContentDbHost` (the usual case, and the test server) the two are one connection and nothing changes. A server with `ContentDbHost` set must run `quests:import` once after updating, since its zones now read `quest_scripts` from the content database (until then the table there is empty and quests load from disk).
- **Not yet:** the `quest_data.import` audit row (section 9) waits for `common/hs_audit` (management.md M2); slice 9 adds it with `quest-data:put`.
- **Live test:** `utils/quests/smoke/quest_data_import.sh`, run from the server folder (`sh utils/quests/smoke/quest_data_import.sh`, `WORLD=` to point at another binary): a hand-written draft imports and exports canonical; an edit of it (a changed reply, a dropped keyword, rules added and reordered, other hand-ins, a changed script) re-imports through the update path and exports as the edited canonical form; export-import-export is byte-identical and the re-import changes nothing; a bad document (and a name that is not its path) is refused with a changed script left unwritten; with `SQL=` set (a command that runs SQL on stdin against the content database), a temporary trigger makes one draft's insert fail inside the transaction, after the scripts were written, and the script checks that the rollback leaves everything as it was; importing the first export puts everything back.
### 11.1 Slice 2 as built

Files: `common/quest_data_compile.{h,cpp}` (no database, no logging: the runner can link it with `quest_data_kinds.cpp`, `perl_regex.cpp` and jsoncpp), `common/quest_data_kinds.{h,cpp}`, `common/quest_data_refs.{h,cpp}`, `common/perl_regex.{h,cpp}`, `world/cli/cli_quest_data.cpp`; tests `tests/quest_data_compile_test.h`, `tests/perl_regex_test.h`; live check `utils/quests/smoke/quest_data_cli.sh` with fixtures in `utils/quests/smoke/quest_data_cli/`.

Where it differs from or adds to the text above:

- **Compiled form.** The exact format 1 (what slice 3's engine reads) is written down at the top of `common/quest_data_compile.h`: keyword tags `"c"`/`"p"`/`"r"`, `money={platinum,gold,silver,copper}`, hand-in ids as sorted string keys, `{"KIND",form=...,args in registry order}`, `["not"]=true`, a reply as `t={pieces}` with token tables `{"name"}`, `{"link",TEXT[,LABEL]}`, `{"silent",TEXT[,LABEL]}`. Strings escape `\n` and `\r` (not a backslash-newline, so a body is one line) and other control bytes as `\ddd`.
- **Forms are required** in the JSON wherever a kind has them; the schema's `default` (the first form, the `quest` spelling where there is one) is what an editor fills in. Defaults for omitted rule keys (`stop` true, `match` contains, `conditions_when` before, `count` 1, money 0, `return_items` rule, `enabled` true) are applied by the compiler; Q1's canonical JSON writes them all.
- **Argument ranges** not given in 3.4/3.5 are chosen in the registry: level 1-255, race and deity 0-65535, activity 0-65535, `faction` action `temp` 0-2, `qglobal_set` options 0-7 and duration 1-16 bytes, `spawn` coordinates ±1,000,000 and heading 0-512, `timer` seconds 0.001-2,147,483, hand-in count 1-65,535, bucket value 4,096 bytes. `quest_reward` arguments are all optional. `world quest-data:schema` prints them.
- **Templates.** Inside `{link:...}` and `{silent:...}`, `}}`, `||` and `{{` are the escapes; a single `{` or a second `|` there is an error. `{silent:TEXT}` without a label is accepted (counted like `{link:TEXT}`). A link's TEXT is at most 64 characters (it is stored in `saylink.phrase`, `varchar(64)`), and its label (TEXT when there is none) at most 256 bytes (`SAY_LINK_TEXT_SIZE`; longer, `SayLinkEngine` writes `<LINKER ERROR>`).
- **Lua patterns** are checked by lstrlib's rules on the `findi`-transformed text (what runs); an unfinished capture is always refused, though Lua raises it only when such a pattern matches.
- **Dead links** are warned only when the quest has say rules (otherwise the script's Lua may answer them). A `pattern` keyword is assumed to match any phrase (it is not run in C++), so it never causes a dead-link warning.
- **The non-stackable warning** counts trade slots: one per non-stackable item, one per stack of a stackable one; more than 4 warns.
- **References** go through `RefLookup` (`DbRefLookup` reads the content tables; slice 5 supplies the next state of an apply). Its `reward` flag is where the registry's retired items and spells will count as missing (R3b); until then `DbRefLookup` has no retirement. The "no script names it" warning runs only once `quest_scripts.data_name` exists (Q6). A result that `CheckReferences` gives an error loses its body (hash 0), as after a compile error: callers test `ok()`, and an empty body means refused.
- **perlre's cap** is 4,096 bytes and applies to `match` and `matchall` (P.m), which see what players type: longer text matches nothing. `subst` and `split` are not capped, because converted plugins run them on text the quest builds (`DiaWind` popup markup, `Multiple_QGlobals` comma lists). The server's RoF2 chat decode (`DECODE(OP_ChannelMessage)`) puts no limit on a say, so the cap is the only bound. The stock RoF2 client sends a say from `CEverQuest::ChatText`, `char[2112]` at +0x17610 (rof2decomp `eq_types.h`), typed into `CWChatInput`, whose limit is 512 characters (170 with the long-names setting; `CChatWindow::CChatWindow` @0x656100); item links add hidden bytes. So a stock say is at most 2,111 bytes, and the cap was raised from 2,048 to 4,096 to stay above it.
- **CLI.** `quest-data:check [NAME|FILE.json ...] [--dir=QUESTS] [--no-refs]`, `show NAME|FILE`, `get NAME|FILE`, `schema`. A `.json` path is read as a file; with `--dir`, NAME is `QUESTS/quest_data/NAME.json` (no NAME: every file there). Without `--dir`, NAME is the content database's draft (slice 1's tables, read in one read-only snapshot; no NAME: every draft); a name with no draft is an error of that quest. `get` prints `base_hash <sha256>` on its first line, then the JSON as stored. `check` exits 1 when any quest has an error. A file whose name breaks the name rule, or that cannot be read, is an error of that quest; the other quests are still checked. The schema refuses what the compiler refuses for scalars (a string up to its length, or a 32-bit integer), `notes` (65,535) and names (no `..`, no leading `/`).

### 11.2 Slice 3 as built

Files: `zone/lua/hs_quest_data.lua` (embedded by `zone/CMakeLists.txt` as `hs_quest_data_lua.h` and preloaded as `hs_quest_data` beside `hs_perl` in `zone/lua_quest_api_extra.cpp`; nothing in the zone calls it until slice 6 adds `quest.data`), `utils/quests/runner/{main.cpp,runner.lua,qtest.py,CMakeLists.txt,mock_state.json}`, fixtures `utils/quests/runner/fixtures/{good,bad}` with `fixtures/run.sh`; test `tests/quest_data_engine_test.h` (the test build embeds `hs_perl.lua` and the engine the same way).

Where it differs from or adds to section 4.1:

- **API.** As 4.1, plus `D.check(env)` (below), `D.owner(f)` (the quest name a handler belongs to, nil for a script's own; what `QuestRegister` will test, slice 6), `D.log` (notices, kept in `D.logged` until the zone points it at its log) and `D.trace` (when set, called with which rule fired or why none did: keyword, condition n, hand-in; for `#questdata trace`). `D.attach` returns whether the quest is published; `D.commit` returns the number of names swapped. `D.prepare` returns `true`, or `nil` and one line per failing quest (`name: why`), sorted; it also refuses a body that does not return a format-1 table with the name it is published under. The hash check of 3.7 stays in C++ (slice 6).
- **Handlers** are one closure per env and event that looks the quest up by name at each call, so a commit that only changes rules needs no env edit; a commit adds or removes the closures when a quest gains or loses all rules of an event, or is deleted (`false`). An env attached to a name that is not published gets nothing until a commit publishes it.
- **Conflicts.** At attach, an env that already has `event_say`/`event_trade` (from the script, or from another `quest.data`) while the data has rules for it fails: `say is quest data NAME; remove one` (or `... quest data A and B ...`). After the script's chunk has run, `D.check(env)` (the runner calls it after the script; the zone will call it at the end of `LuaParser::LoadScript`, slice 6) fails the load the same way when a say or trade the data has rules for is no longer the engine's handler, which catches a `function event_say(e)` written below the `quest.data` call; a handler the script cleared is put back. At a commit, a Lua handler is kept and `D.log` says so once per env and event; so is another quest's handler in the same env (`quest data B: say is quest data A in this script; B's say rules are not used there`), which attach refuses and a later change to B's rules can create. A hook missing at attach fails the load (`quest data NAME names hook H, which the script does not define`); one that a later commit makes necessary is logged at the commit and raises `quest data NAME: hook H is missing` if a rule reaches it (the apply is not refused: world cannot see scripts, and refusing would leave the zone behind until the script changes).
- **Values.** Conditions convert like `P.n`/`P.s` with the engine's own copies (it does not require `hs_perl`). `bucket` compares like `qglobal` (`eq`/`ne` as text, the others as numbers); `task_*` and `spell_scribed` are true for any true value but 0. `timer` passes `seconds * 1000` rounded to an integer. `qglobal_set` form `tar` with `"self"` passes `e.self:GetNPCTypeID()`, `e.other:CharacterID()` and `eq.get_zone_id()`. `quest_reward` builds `{copper, silver, gold, platinum, itemid, exp}` with only the arguments given. Links without a label call `eq.say_link(TEXT)` / `eq.say_link(TEXT, true)` (luabind matches by arity).
- **Runner.** `quest.data(name, hooks)` in `runner.lua` reads `ROOT/quest_data/<name>.json`, compiles it with `hs_quest_compile(json) -> body | nil, errors` (`main.cpp`; it links `quest_data_compile.cpp`, `quest_data_kinds.cpp` and jsoncpp), prepares, commits and attaches it in the script's env. A missing file is a load error in the runner (the zone will only log it), so a fixture cannot pass by doing nothing. The package rule of 3.8 is applied by file name (`player*.lua`, `global_*.lua`, `zone.lua`, `items/`, `spells/`, `encounters/`: not NPC scripts). The runner's `quest.npc` mock refuses to replace a handler the engine owns, as `QuestRegister` will.
- **Cases.** `qtest.py`'s `data_cases(doc)` (section 8) is built here, not in slice 4, because `smoke` needs it to run a one-line stub at all: `smoke` and `cases` append the data cases of every `quest.data("NAME")` a script names; `check` replays only the recorded cases in `.tests/`, so new data cases reach it once the traces are recorded again. A condition varies only its own event's cases (a say rule's condition the say cases, a trade rule's the trade cases). Every base case comes first, then the states of the say and trade conditions interleaved; past 400 cases the rest are dropped with a warning on stderr (`warning: quest data NAME: N cases, only the first 400 run; ...`). `record-lua` and `diff` stay in slice 4. Faction "none" uses a new case key, `"unset": {"client": ["faction_level"]}`; buckets come from `state.client.buckets` (only when a case sets it, so old traces do not change). `mock_state.json` answers `GetBaseRace` and `GetGM` from new state keys `base_race` and `gm`, both 0, the value the generic `Get*` answer gave before. Task and spell conditions have no true side in the mock; hooks' true side is the script's.
- **Fixtures.** `good/` holds a Tillin-shaped quest (hail chain, bounty, `cash_random`, `return_items` always), a quest with every keyword match, conditions with `not`, hooks wrapped with `P.handlers` and Lua `signal`/`timer` handlers, and a trade-only quest whose say stays Lua; its reviewed traces are in `good/.tests`. `bad/` holds one script per load error above.

### 11.3 Slice 4 as built

Files: `utils/quests/convert/lua2data.py` (the converter), `utils/quests/convert/luaparse.py` (its Lua parser), `utils/quests/runner/qtest.py` (`diff`, `record-lua`, `same_call`), `utils/quests/runner/mock_state.json`; tests `utils/quests/convert/tests/` (`root/` fixtures, `expected/` goldens, `test_lua2data.py`, `run.sh`, `tree.sh`) and `tests/quest_data_convert_test.h` (every expected JSON is canonical and compiles).

```sh
utils/quests/convert/lua2data.py ROOT [SCRIPT.lua ...] --report [-v] [--json]   # counts and reasons; writes nothing
utils/quests/convert/lua2data.py ROOT [SCRIPT.lua ...] --write [-v] [--jobs=N]  # write, diff, put back what differs
utils/quests/convert/lua2data.py ROOT SCRIPT.lua --show                         # one script's JSON and new script
utils/quests/convert/tests/run.sh          # fixtures with the runner (in the build container)
utils/quests/convert/tests/tree.sh QUESTS  # report, write and diff on a copy of a whole tree
```

Result on the test server's quests (commit `4c0c49d`): `--report`: 7,900 scripts, 4,530 NPC scripts with say or trade; 1,895 entirely data, 353 more with say and trade data and other Lua kept, 1,196 with one of the two, 1,086 with neither; say handlers 3,192 of 4,254 (75.0%), trade 1,279 of 3,091 (41.4%). The main reasons a handler stays Lua: 645 trade handlers that only give the items back (no hand-in rule; data cannot run on every trade), locals (436), 92 `plugin.try_tome_handins`, chains followed by more code (132), ifs inside hand-in branches (71). `--write` on a copy wrote 3,443 scripts (1,894 entirely data) and put back 1 whose traces differed (`crescent/Blacktalon_Teel-qa.lua`), in about two minutes on 32 threads; `qtest.py diff` of the tree against the copy: 3,443 scripts, 61,439 cases, 0 differences. Captain Tillin converts with only `event_signal` left (his 18815 rule's `GiveCash(math.random(10), ...)` and `eq.spawn2` are `cash_random` and `spawn`). Fewer than section 7's estimate (about 2,600 entirely data): the classifier counted trade handlers that only return items and handlers with a local as data.

Where it differs from or adds to section 7 and 8:

- **Parser.** `luaparse.py` parses all of Lua 5.4 (every script of the tree parses), with spans and comments; recognition, not the parser, decides what converts.
- **Strings.** A reply, keyword or name with a byte outside printable ASCII keeps its handler in Lua (the JSON is UTF-8, the scripts Latin-1; the bytes said would change). Arguments the binding takes as text (qglobal names and values, durations, timer names, bucket keys and values) convert only as string literals: luabind passes no number as a `std::string`, so a number there was an error the data would not repeat.
- **`plugin.try_tome_handins`** (owner's answer 29, keep it as a hook): the call stays where it is, in Lua (open question 9, resolved). A trade rule fires only on its own hand-in, so a call that runs after every trade cannot be a rule or a rule's hook; such a trade handler stays Lua (92 on the test server), and the script's say handler still converts. A quest-level "every trade" hook would cover it; it needs a format and engine change (slices 1 to 3), not a converter one.
- **Chains.** The last `if` of a handler is treated as a chain (its guaranteed last rule gets `stop`); a branch whose rules may all fail to fire is followed by a rule with the branch's keywords and conditions, no action and `stop` (section 3.3's nested case), except in the last branch. A chain followed by more statements stays Lua. Hand-ins joined by `or` are one rule per alternative (only as the last statement). A gate's conditions copied onto several rules are refused when an earlier one of those rules has an action that changes what they read (exp and level, faction, buckets, tasks, spells).
- **Hand-ins joined by `and`** stay Lua (changed after review; section 7 had them summed into one hand-in): `NPC::CheckHandin` uses up a hand-in's items when it matches even if a later one fails, which an all-or-nothing rule cannot do (fixture `refuse/And_Handins.lua`). `diff`'s Lua cases now also run each `and`-joined `check_handin` alone, so a partial hand-in shows whatever the item ids' order.
- **`P.n(text) == N`** on a qglobal or bucket becomes two conditions, `ge N` and `le N`: the engine compares a qglobal's or bucket's `eq`/`ne` as text, so `"3.0"`, `"03"` or `" 3"` would not equal 3 as they did through `P.n`. `P.n(text) ~= N` (an `or` of two numeric tests) and `not (P.n(text) == N)` stay Lua. The data cases now also set the value as `N.0`, so `diff` tells a text compare from a numeric one.
- **State the Lua read once.** The engine reads qglobals once per event (as `P.qglobals`) and every faction condition live. A handler stays Lua when a rule that does not stop clears the event's qglobal copy (`quest.delglobal(x); qglobals.x = nil`) and a later rule tests `x` (the Lua sees it unset, the engine's copy still holds it), or, in a handler with `local fac = GetFaction(...)`, when a rule that does not stop changes faction and a later rule tests faction (the Lua tests the start-of-event value). Fixtures `refuse/Cleared_Qglobal.lua`, `refuse/Faction_Local.lua`; the mock does not change state on these actions, so `diff` alone could not see either.
- **Put back.** `diff` runs every data case of a script (no `DATA_CASE_LIMIT`, which stays for `smoke`, `cases` and `record-lua`), so no converted quest is kept on part of its cases; `tree.sh` fails if a case list was cut anyway. The fixture that `--write` puts back is `refuse/Class_Spelling.lua` (from `crescent/Blacktalon_Teel-qa.lua`: the Lua's `GetClassName() == "Shadowknight"` never matches the zone's `"Shadow Knight"`, the data's class 5 does); `test_lua2data.py` also checks the put-back with a stubbed `diff`.
- **Spellings.** The `eq.` forms of signal, depop, spawn and timer convert, and `quest.signalwith`, `quest.depop[_withtimer]`, `quest.settimer`, `quest.spawn2` (each is the same call in the zone); `quest.unique_spawn`, `quest.signal`, `quest.assigntask`/`updatetaskactivity` and positional `QuestReward` stay Lua. `MT.*` colours are resolved from the runner's constants.
- **Scripts.** The `quest.data("NAME")` line goes where the first removed `function event_` was, or before `quest.npc(...)`. A `quest.npc` left with no handlers is dropped when its target is `{zone = Z, file|name = F}` and the script is `Z/F.lua` (it attaches the same way by path); otherwise it stays. A script left with nothing but `require` locals becomes the stub, and its other comments become the quest's notes. Comments inside a converted rule become its `note` (joined with `; `; longer than 255 characters, the quest's notes).
- **qtest.py.** `diff` with no scripts takes those that changed between the folders (or whose quest data did), and takes the folder's name out of error texts; `normalize` makes calls that are one call in the zone compare equal (`same_call`: `quest.exp` and `Client:AddEXP`, `quest.ding` and `SendSound`, the pairs above, default arguments written out), for `check` too. Lua cases now find `x = function(e)` handlers, `P.m` say texts and `plugin.check_handin` hand-ins. The mock's `GetGM` answers `false` (the binding's boolean; a `0` is true in Lua), a class case sets `class_name` with `class`, and the "no faction" case is made only for form `quest` (`Client:GetFaction` always answers a level).
- **No hooks** are made (v1), as planned.

### 11.4 Slice 5 as built

Files: `common/quest_data_domain.{h,cpp}` (the handler, `hs_quest_published`, the reconcile and drift), the `drift` and
`moved` hooks in `common/content_domains.{h,cpp}` and their calls in `RunApply` (`common/content_apply.cpp`) and
`Feed::Adopt` (`common/content_feed.cpp`), `ReadDraftsEach` in
`common/quest_data_store.cpp`, registration in `world/main.cpp` and `hs-control/main.cpp` (both make the draft tables
and `hs_quest_published` first, outside any transaction), the quest count in world's apply answer
(`world/world_content_feed.cpp`), `#content` usage text; tests in `tests/content_feed_test.h` (`QuestDomainTest`,
`QuestFreshSetTest`, `QuestInvalidTest`, `QuestBootTest`, `QuestDriftTest`, `QuestMovedTest`, over an in-memory `ApplyStore` and
`PublishStore`); live script `utils/quests/smoke/quest_publish.sh` with its playprobe quests.

Where it differs from or adds to section 5:

- **The bump decision is a hook.** The `DomainHandler` of N1 had no way for a read to ask `Plan` for `force_bump`, so
  N1's interface gained one optional hook, `drift(db, source, differs, error)`, called by `RunApply` after the read
  (same snapshot, not for adopt). When a domain reports a difference the apply plans with `force_bump` and ORs that
  domain's bit into the mask, so a repair-only version names domain 22 (`Changes.keys` empty). `#content apply`
  answers `...; quest data: hs_quest_published repaired, no quest changed`, or `...; 3 quests changed`.
- **A repair another process journaled still reaches zones.** A repair-only version has no journal row, so a mask
  measured from journal rows (world's adopt of hs-control's publish, or a world apply that catches up with it) would
  lack bit 22. A second optional hook, `moved(db, since, moved, error)`, answers whether the domain's own table has
  rows above a version (`SELECT 1 FROM hs_quest_published WHERE version > N LIMIT 1`); `RunApply` ORs it into an
  adopt's mask, and into `ApplyOutput.moved_domains` when the journal is ahead of the served version, which
  `Feed::Adopt` keeps when it measures the changes again from the served version (with the apply's own mask). A
  read that fails counts as moved (zones reload, never the reverse).
- **Drift is wider than 5.4's** `json_hash`/`deleted`: a live quest with no row or a tombstone (missing), a row of
  another JSON hash, a body that is not its `hash`, or (in an apply, which compiles) a body that is not what the
  compiler makes now, or whose `has_say`, `has_trade` or `hooks` are not the compiler's (differing), and a live row no
  quest has (`not deleted`). So a body, flag or hook edited by hand, with or without its hash, is repaired as well,
  and forces its own version. `#content status` runs on world's main loop, so it reads no bodies and does not
  compile: it reports 5.4's drift against the journal (missing, tombstoned, another JSON hash, not deleted:
  `Quest data: N published.`, then `Quest data drift: ...; the next #content apply repairs them.` when any). An
  edited body, flag or hook is not shown there; the next apply finds it and answers `... repaired, no quest changed`.
  "Against the journal" is the journal itself: the status hook reads the live domain-22 rows of `hs_content_feed`
  (`PublishStore::ReadJournal`, key and hash only), not the served state `HandlerStatus` is given. After a refused
  boot the feed serves the last version without the quests the boot withheld, so comparing with it showed their
  live published rows as `1 not deleted` although the next apply, which plans from the journal, deletes nothing
  (wave 5, W4F; `QuestBootTest`, and step 4 of `quest_publish.sh` checks status after the refused boot).
- **Compile once per apply.** The read keeps the drafts, the drift hook compiles them, validate adds the reference
  checks (one batch for all quests, in the apply's snapshot, so an item the apply deletes is missing even for an
  unchanged quest), and the write takes the validated bodies. They are kept in a thread-local scratch (read, drift,
  validate and write run one after the other on one thread in every caller) and checked by the JSON hash before
  use; a stale or missing one is compiled again from a fresh read, and a draft that changed after the read fails
  the write ("the quest drafts changed during the apply; apply again").
- **A draft whose rows make no document** (bad args, a repeated seq) does not fail the read: `ReadDraftsEach` reads
  quest by quest, the quest gets a row with a hash no JSON has (`BrokenRow`), and validate refuses it with the
  reason. Only a database error fails the read, as 5.3 decides.
- **Warnings** are reported for the quests this apply changes (all of them on a fresh set); an unchanged quest's
  were reported when it was applied. Errors are reported for every quest.
- **Write.** Upserts at the new version every live quest whose row is missing or differs, every changed quest, and
  all of them on a fresh set; a tombstone (empty body, `hash` of "") for each quest deleted now and each live row
  the plan does not hold live. Statements of about 1 MiB. `hooks` longer than 1,024 bytes is a validate error.
- **Timing** (5.6): validate records how long compiling and checking every quest took; `#content status` shows the
  last (`The last apply compiled and checked N quests in X s.`). Not yet measured with the converted test server
  quests: the live script prints it.
- **Restore hook**: `history`, `restore` and `keep` landed with R6 (`common/quest_data_domain.cpp`); Q7 (11.6) routed them through `PublishStore` and added the domain-22 tests and `data_undo.quest`.

### 11.5 Slice 6 as built

Files: `zone/quest_data.{h,cpp}` (`hs::quests::data::ZoneQuests`: `quest.data`, the reads at script load, the
prepare/swap pair, `#questdata`'s facts; no zone globals, so the unit tests link it), `zone/quest_data_zone.cpp`
(`InitZone`: the content database, the zone's name and content version, the pair registered for domain 22, called
from `zone/main.cpp`), `zone/lua_parser.cpp` (`OnNewState` after `MapFunctions`; `BeginLoad`/`AfterLoad`/`EndLoad`
around a script's chunk), `zone/lua_quest_api_extra.cpp` (`quest.data` in quest states; `QuestRegister` refuses an
engine handler), `zone/zone_content_registry.{h,cpp}` (`Pending()`, the notice a pair prepares for),
`zone/gm_commands/questdata.cpp`, `zone/lua/hs_quest_data.lua` (`D.load`), `common/database/script_store.{h,cpp}`
(`DataName`, the `data_name` column), `common/quest_data_refs.cpp`; tests `tests/quest_data_zone_test.h`,
`tests/script_store_test.h` (`DataNameTest`); live `utils/quests/smoke/data_live.sh` with `data_probe.py`,
`data_warm/v1/v2/bad/remove.quest`, and `data_adopt.sh` with `data_adopt.quest`.

Where it differs from or adds to sections 3.8, 4.3, 4.4 and 10:

- **`data_name`.** `ScriptStore::DataName(body)` records the name of the first line that starts (after blanks) with
  `quest.data("NAME"` or `quest.data('NAME'` (the parenthesis may be left out); a computed name, an escape, a name
  longer than 64 or one that cannot be a quest's is not recorded (the script still runs it; the zone then reads that
  name alone). `EnsureTable` adds `data_name VARCHAR(64) NULL` with its key and, only when it adds it, sets every
  `handlers` to NULL, so the stale rule rescans each script once and fills both (step4-plan.md conflict 13). The
  rescan, `quests:import` and the stale fill write it with `attach` and `handlers`. Q2's "no script calls
  quest.data(NAME)" warning now also waits until no script row is stale, so the first apply after the column is added
  does not warn every quest.
- **Package.** The loading package lives in `ZoneQuests` (`BeginLoad`/`EndLoad`, nested loads restore the outer one),
  not in a `LuaParser::loading_package_` member. `quest.data` outside a load, from a function instead of the main
  chunk, or from another Lua state fails; add-on sandboxes have no `quest.data` at all (no `package` library).
- **Load errors.** After a chunk ran, `D.check(env)` runs for a package that called `quest.data`; a say or trade that
  is both data and Lua fails the load (`loaded_` is not set, the error goes to the quest error list), as an error in
  the chunk does.
- **Reads at load.** The batch (one query, `quest_scripts.data_name` under `<zone>/` or `global/`, live rows only)
  runs at a state's first `quest.data`; a name not in it is read alone once per state. Bodies load one quest at a
  time through `D.load` (prepare and commit outside a pending live change, taking the name out of a pending
  prepare), so one corrupt body (hash mismatch, logged) does not keep the others out.
- **Prepare.** Reads only the names a script attached in this state (published or not) and the names the engine holds
  (the batch loads quests whose scripts have not loaded yet; they follow the versions too), above the version the tables
  are current at, or all of them on another set, a lower version or a version that names no domains. A row whose
  hash equals what the zone holds is not loaded again. A body that is not its hash fails the prepare with
  `quest data NAME version V: the published body does not match its hash`, which is the reason world gets in `Taken`
  (`ok = 0`); nothing is swapped and the registry retries. A zone with no `quest.data` never loads the engine.
- **Swap.** `D.commit`, then the version the tables are current at moves to the swapped one; the zone logs
  `Quest data: [N] quests changed at content version [V]`. The Find window's cache already goes stale on every
  domain at the swap (N5's hook), so Q6 drops nothing itself; `SetOnSwap` is there for Q10.
- **`#reloadquests`** makes a new Lua state: everything is forgotten (a pending prepare too) and read again at its
  first `quest.data`.
- **Own chunk only.** `quest.data` checks that the calling main chunk's `_ENV` is the loading package's env
  (`registry[package]`); a chunk run with `load` or `dofile`, or a module the script requires, has `_G` as its env and
  is refused, so the handlers never land in `_G` where every package would find them.
- **`#questdata`** (status 80): for the targeted NPC (`npc_<type id>` package) each quest data name its script
  attached, its published version, rule counts, `return_items`, hooks, and whether the script's say and trade are the
  data's, another quest's or Lua; `#questdata trace on|off` sends this GM the engine's trace (which rule fired, or why
  none did) for those names until off or the GM leaves the zone.
- **The one-tick test** uses `ZoneSwap` with a pair standing in for the registry's items (domain 16) rather than
  real segments: what it proves is that both pairs prepare before anything swaps, swap in the same `Swap`, and that
  the quest pair's failure drops the other.
- **Slice 5's adopt, zone side.** World's adopt of an hs-control publish sends the version with bit 22 (the journal
  rows, or the `moved` hook for a repair); the zone side is the same prepare/swap. `data_adopt.sh` checks it live.

### 11.6 Slice 7 as built

Files: `common/quest_data_domain.{h,cpp}` (`PublishStore` gained `GetDraft`, `WriteDraft` and `DeleteDraft`; the
`history` and `restore` hooks go through it), `tests/content_history_test.h` (`QuestHistoryTest`, `QuestRollbackTest`,
`QuestRollbackRefusedTest`, `QuestSelectiveTest`: the real domain-22 handler over drafts and `hs_quest_published` in
memory, inside R6's `HistoryStore`, whose transaction takes them back), `tests/content_feed_test.h` (its in-memory
store implements the three), live `utils/quests/smoke/data_undo.quest.in`, `data_redo.quest.in`, `data_apply.quest`, `data_refuse.quest`, the
`refuse` stages of `data_probe.py` and steps 5 and 6 of `data_live.sh`.

Where it differs from or adds to 5.5 and the slice table:

- **The tests are in `tests/content_history_test.h`**, R6's suite (`HistoryStore` keeps history as the SQL store does),
  not `tests/content_registry_test.h`, which has no apply.
- **Through the store.** R6's hooks called `GetDraft`, `WriteDraft` and `DeleteDraft` on the database directly, so no
  unit test could reach them; they now go through `PublishStore` like every other read and write of the handler. The
  SQL store calls the same functions (`updated_by = 'restore'`), so nothing changes on a server.
- **Restore checks the row.** A history row that is not a quest document, or whose `name` is not its key, is refused
  (`quest K could not be put back: its history names quest X`) rather than written under the other name.
- **What the tests prove:** the baseline and each apply's entries are the canonical JSON whose hash is the journal's,
  a deleted quest's entry is a delete with no data, an unchanged quest gets none; undo puts a changed quest's old JSON
  back, brings a deleted quest back and removes an added one, with `hs_quest_published` rewritten at the new version
  (kind 3) and bit 22 in its mask; a rollback forward (kind 4) puts the later state back; an unapplied quest edit
  refuses an undo and stays; a rollback to a quest giving an item deleted since is refused with
  `item N does not exist`, and no draft (of any quest), journal row, version, history or published row changes; a
  selective apply of one quest keeps the other edited quest published at its applied JSON, and an undo after it is
  refused until that edit is reverted.
- **Live, more than the design's quest:** `data_undo.quest` (written by `data_live.sh` from `data_undo.quest.in`)
  also checks Aenia (unchanged at v2) still answers v1 and `#content history quest qeynos/Captain_Tillin` names this
  run's undo (`(undo to vV1)`); `data_redo.quest` (from `data_redo.quest.in`) rolls forward to v2 with
  `#content rollback V2`; `data_live.sh` then checks Tillin's history rows in SQL, this run's only: the undo's version
  (kind 3, `rollback_to` v1's) holds v1's JSON, and his newest entry is the rollback's version with v2's JSON.
- **Versions are pinned.** `data_live.sh` reads the version after v1's and v2's applies; the undo runs only when v2's
  came right after v1's and is still current (else another version came between: `#content undo` would not go back
  to v1, or would revert someone else's change, so the step fails without running). The quests expect the exact
  versions (`rolled back to version V1: version V2+1`, then `V2: version V2+2`), and the version is checked again
  before the rollback. A few seconds remain between a check and the command.
- **A refused undo, live (step 6).** The unit tests prove all-or-nothing for the in-memory store only; the SQL store
  rests on `data::WriteDraft` and `DeleteDraft` starting no transaction (noted at their declaration). So the live
  test refuses one: `data_probe.py refuse` writes a scratch faction (`faction_list` 99901, not a content domain, so
  deleting it is no unapplied edit) and a scratch quest `qeynos/Data_Probe_Refuse` whose say rule changes it;
  `data_apply.quest` applies it; `data_probe.py refuse_drop` deletes the quest's draft and the faction, and
  `data_apply.quest` applies the removal; `data_refuse.quest` runs `#content undo`, which writes the quest back in the
  rollback's transaction and is refused (`faction 99901 does not exist`). SQL then shows no draft of the quest, the
  version unchanged, and no version or history row after it. `data_probe.py remove` (the cleanup) deletes the scratch
  quest and faction too.

### Live test (slice 6, again after slice 8)

As built, `utils/quests/smoke/data_live.sh HOST USER PASS CHAR` (with `QUESTS`, `MARIADB`, `PLAYPROBE`) runs it:
`data_warm.quest` first (both NPCs answer with their Lua, so both zones are up and both scripts loaded before the stubs
are written; a script loads when its NPC first needs it and would otherwise read the stub), then v1, v2 and bad as
below, then `data_probe.py remove` and `data_remove.quest` (drafts deleted, original scripts back, apply, reload).
`data_adopt.sh` (on the M4a build, hs-control running) is the same edit published through `hs-control
content:publish` and `hsctl content published`.

Played by the Hailstone client's playprobe (`--quest`), GM character with status 255, on the test server. NPC names use underscores: `ask` and `give` take the first word as the name (`tools/quest_probe.h:323-328`).

The probe sets up with `utils/quests/smoke/data_probe.py`, as `probe.py` does for the script store (`utils/quests/smoke/probe.py`):

- `v1` runs `lua2data.py --write` on copies of `qeynos/Captain_Tillin.lua` and `qeynos2/Aenia_Ghenson.lua` (real converter output: Tillin keeps `event_signal` in Lua), then **by hand** appends ` (data v1)` to both hail replies, so a check fails if the old Lua answers. It prints SQL for the drafts and the stubs.
- `v2` and `bad` are hand edits on top of v1 (below).
- `remove` restores: `./bin/world quests:import` from the unchanged quests repository, `#content apply`, `#reload quest global`.

`#rq` reloads only the GM's zone (`zone/gm_commands/reload.cpp:61`, `SendReload(t, is_global)`), so after stubs change the probe runs `#reload quest global`, which reloads every zone. Data changes alone need no reload.

The character holds none of 18027, 10070, 13005, 13305 at the start. `expect-chat` looks at chat since the last `expect-chat` and then clears it (`quest_probe.h:507-511`), so each check uses text that is on one line.

`utils/quests/smoke/data_v1.quest` (after `data_probe.py v1 | mariadb <content db>`: drafts and stubs written, not applied):

```
# Quest data, live (docs/server/quest-data.md): drafts are not seen until applied; applied data runs; Lua stays
stop-on-fail
zone qeynos2
hail Aenia_Ghenson
expect-chat daughter of Dranom
say #content apply
wait 10
say #reload quest global
wait 5
hail Aenia_Ghenson
expect-chat (data v1)
ask Aenia_Ghenson boyfriend
expect-chat Behroe Dlexon
ask Aenia_Ghenson oh glistening crimson rose, you would be such a catch. oh beautiful thornless rose, your essence has no match
expect-item 18027
zone qeynos
hail Captain_Tillin
expect-chat (data v1)
say #si 13915
give Captain_Tillin 13915
expect-chat One less gnoll
expect-item 10070
say #si 13005
give Captain_Tillin 13005
expect-item 13005
```

The first `hail` runs before the apply: the old Lua answers (the stub is in `quest_scripts` but the zone has not reloaded, and the data is not published). The `(data v1)` checks prove the data runs; the stubs have no say handler of their own.

`utils/quests/smoke/data_v2.quest` (after `data_probe.py v2`: Tillin's 1-fang rule replies `Data probe v2` and rewards 13305 instead of 10070; not applied):

```
# Edits reach players at #content apply, without #rq or zoning
stop-on-fail
zone qeynos
expect-no-item 13305
say #si 13915
give Captain_Tillin 13915
expect-chat One less gnoll
expect-no-item 13305
say #content apply
wait 10
say #si 13915
give Captain_Tillin 13915
expect-chat Data probe v2
expect-item 13305
```

`utils/quests/smoke/data_bad.quest` (after `data_probe.py bad`: Tillin's 1-fang reward is item 999999999, and Aenia's hail reply becomes `Data probe bad`):

```
# A bad edit is refused whole: neither Tillin's nor Aenia's change goes live
stop-on-fail
zone qeynos
say #content apply
wait 10
expect-chat item 999999999 does not exist
say #si 13915
give Captain_Tillin 13915
expect-chat Data probe v2
zone qeynos2
hail Aenia_Ghenson
expect-chat (data v1)
```

`utils/quests/smoke/data_undo.quest` (slice 7, built as `data_undo.quest.in`, which `data_live.sh` fills with the versions; as built it also nukes the probe items first, expects the exact versions, checks `#content history` and Aenia, `data_redo.quest` rolls forward again, and `data_refuse.quest` checks a refused undo leaves nothing: 11.6; after `data_bad`'s drafts are reverted with `data_probe.py v2`, so the tables hold v2 and v2 is applied):

```
# #content undo puts the previous quest data back live
stop-on-fail
zone qeynos
say #content undo
wait 10
say #si 13915
give Captain_Tillin 13915
expect-chat One less gnoll
expect-item 10070
```

Not covered live: money hand-ins (playprobe has no verb to put money in a trade; adding one is a change in the client repository and needs the owner's approval) and faction gates (no GM command sets a character's faction to an exact level). Both are covered by the runner and the engine tests.

### 11.6 Slice 10 as built

Files: `common/hailstone/quest_npcs.{h,cpp}` (`Script`, `FindScript`, `DataFlags`, `Flags`; `ScriptFlags` now walks
through `FindScript`), `common/database/script_store.{h,cpp}` (`DataNameOf`, the stored `data_name` kept beside
`handlers` at load), `zone/hailstone_quest_npcs.{h,cpp}`, `PublishedFlagsSql`/`PublishedDataFlags` (the batched read of
`hs_quest_published`, its query passed in) in `common/hailstone/quest_npcs`, `ZoneQuests::Running` and the `has_say`/
`has_trade` it holds per quest in `zone/quest_data.{h,cpp}`; tests `tests/quest_npcs_test.h` (`FindScriptTest`,
`DataFlagsTest`, `PublishedFlagsTest`), `tests/script_store_test.h` (`DataNameOfTest`),
`tests/quest_data_zone_test.h` (`RunningTest`); live `utils/quests/smoke/data_npcs.sh` with
`data_npcs_lua/v1/say/off.quest`.

Where it differs from or adds to section 10:

- **Two passes.** `QuestNpcs::Build()` first finds each NPC type's own script (`FindScript`: its handlers and its
  `data_name`), then gets the flags of the names those scripts give (below), then ORs: `flags = handlers |
  DataFlags(has_trade, has_say)`. A disabled quest gives 0 (its `has_say`/`has_trade` are 0).
- **What the zone plays, not only the published table.** The zone takes new quest data only at the registry's swap and
  holds the old version while a prepare fails (a hash mismatch, a load conflict) and is retried, so the published row
  can be ahead of what NPCs run. A name the zone's quest state has read takes the flags of the version it holds
  (`ZoneQuests::Running`: `has_say`/`has_trade` are read with the body and kept per quest, staged with it at the
  prepare, put in at the swap); a name a script attached that the state holds nothing for (unpublished, deleted, or
  a version it refused) gives nothing. Only names no loaded script has named yet are read from `hs_quest_published`
  (`SELECT name, has_trade, has_say FROM hs_quest_published WHERE deleted = 0 AND name IN (...)`, 500 names a query),
  since that row is what their script reads when it loads; a name with no live row gives nothing. When that read fails
  it is logged, those names keep their Lua flags, and the batches read before the failure count.
- **A default script naming quest data** marks no NPC (as a default's handlers do not).
- **Disk mode** (`quests.source` `files`, or a path outside the store) scans the file for both `Handlers` and
  `DataName`, once per build.
- **Cache.** Besides N5's hook on every domain, `ZoneQuests::SetOnSwap` marks the list stale after a swap that
  changed quest data, so the push follows the point at which the zone runs the new rules (and, with the flags taken
  from what the zone holds, a rebuild before that swap still shows the old ones).

### Live test (slice 10)

`utils/quests/smoke/data_npcs.sh HOST USER PASS CHAR` (with `QUESTS`, `MARIADB`, `PLAYPROBE`, as `data_live.sh`; the
N0 playprobe verbs): `data_npcs_lua.quest` (Tillin's stock Lua lists him with 3; the hail loads his script), then
`data_probe.py v1` (lua2data.py's draft and stub) and `data_npcs_v1.quest` (apply, `#reload quest global`, the data
answers the hail, `expect-quest-npc Captain_Tillin 3`; every apply in these quests is followed by `expect-chat
Content applied`, so a refused apply fails on its own line), with the SQL checks that the stub's row has `handlers` 0 and
`data_name` `qeynos/Captain_Tillin` and the published row `has_say` 1 `has_trade` 1 (so the 3 comes from the data);
then the draft's trade rules are deleted and `data_npcs_say.quest` sees 3, applies, and gets 2 pushed; then the draft
is disabled and `data_npcs_off.quest` sees Tillin leave the list at the apply. The cleanup always runs:
`data_probe.py remove`, `data_remove.quest` (tombstones, reload, the stock Lua answers), `data_npcs_lua.quest` again,
and the script row's `data_name` is NULL. Run it with no other quest data probe in progress (it shares
`data_probe.py`'s drafts of Tillin and Aenia).

### 11.7 Slice 8 as built (tooling; the live conversion is the integrator's)

Files: `utils/quests/convert/batches.py` (plan, one batch's offline run with its gates, `same`, `qdcheck`,
`baseline`, `compare`), `utils/quests/convert/q8_batch.sh` (where world runs: `plan`, `prepare`, `import`, `revert`,
`revert-all`), `world quests:import --expect=FOLDER` and the import's audit rows (`common/database/script_store.cpp`),
`utils/quests/smoke/q8_live.sh` with `q8_apply.quest` (the host: hails before and after, in game),
`utils/quests/convert/tests/q8_offline.sh` (every batch in order on a copy of a whole tree); tests
`utils/quests/convert/tests/test_batches.py` and steps 6 to 8 of `utils/quests/convert/tests/run.sh` (a real batch of
the fixtures; `q8_batch_test.sh`, q8_batch.sh against a stand-in world; `q8_live_test.sh`, q8_live.sh against a
stand-in playprobe), and `ImportExpectTest` / `ImportAuditTest` in `tests/quest_data_store_test.h`. `data_probe.py`, `data_live.sh` and `data_npcs.sh` now also work on a quests repository where Q8 converted
qeynos and qeynos2.

Where it differs from or adds to the slice table:

- **Where.** The conversion is done in the server's quests repository, hs-control's `quests_git`
  (`/server/quests-git` on the test server), never in the stock ProjectEQ clone `/server/quests`, which stays as it
  is (it is still where the recorded traces `.tests` are read from, and what `data_probe.py` falls back to). Every
  database and repository write goes through world: `quests:import` of the converted copy (scripts and drafts in
  one transaction), then `quests:export REPO --commit` with the batch's report as the commit message (one commit per
  batch, taking the `hs_quests_git` lock as hs-control does). Nothing writes the repository's files directly.
- **Batches.** `batches.py plan` groups whole zones (top folders; `global/` is a zone here) by name into batches of
  about 250 converting scripts, `qeynos` and `qeynos2` first (Tillin and Aenia: the NPCs the live tests know). The plan
  is made once (`q8_batch.sh plan`, `PLAN`) and the batches are numbered from it. On the test server's quests
  (`quests-git` at `9f85f70`, the same scripts as `4c0c49d`): 16 batches, 3,444 scripts, 66 zones with nothing to
  convert.
- **Gates of a batch** (`batches.py run`, on copies: `before` is the repository with `/server/quests/.tests` as its
  `.tests`, `after` is `lua2data.py --write` on the batch's NPC scripts): *scope* (only the batch's zone folders and
  `quest_data/<zone>/` changed, every change a kept conversion with its document), *documents* (strict JSON, format
  1, named by its path), *diff* (the gate's own `qtest.py diff` of what was kept, every case, 0 differences) and
  *check* (the recorded traces of every converted script give the same result before and after; "still passes" is
  taken as "no case changes": a case that already failed with the Lua must fail the same way, and on the test server
  some Perl-recorded cases fail with the pl2lua Lua already). Then `world quest-data:check --dir=after NAMES` with
  the reference checks before the import and `quest-data:check NAMES` on the drafts after it: no errors, and no
  warning but the three the Lua had as well (a dead link, a say rule that can never fire, a hand-in needing more than
  4 slots), which conversion must keep; "no script calls quest.data" passes only before the import.
- **Kept in Lua: data the database refuses** (found live, batch 3). Some stock scripts name rows this database does
  not have (`butcher/Horgram` and three others test and update task 4, "TODO Update Task ID's"): the Lua simply never
  matches, but the converted document fails `quest-data:check`'s reference checks. Conversion must not change
  behaviour, so `prepare` then prepares the batch once more with those quests kept in Lua (`batches.py refused` lists
  the quests the errors name; `batches.py run --keep-lua=FILE` leaves them unconverted; the report's "Kept in Lua"
  list, `status.json` `kept_lua` and `batch-N/keep_lua.txt` name them; the first attempt stays in
  `batch-N.refused`). Any other problem, or a refusal on the second attempt, stops `prepare` as before.
- **Import checks.** `import` refuses unless the gates passed, the repository is still at the commit `prepare`
  exported, and a fresh export of `quest_scripts` equals `before` (no publish in between). The import itself runs
  `quests:import after --expect=before`: world compares `quest_scripts` (by checksum) and the drafts (canonical JSON)
  with `before` inside the import's transaction, under the publish lock `hs_content_publish` that every writer of
  them takes (hs-control's publish, `quest-data:put`, the import), so a publish that lands between the shell's check
  and the import is refused, never overwritten (the differing files are named; prepare the batch again). After the
  commit it checks that the commit holds exactly the batch's files and that the repository is byte for byte
  `after`, which is also the check that every document was canonical (export writes the canonical form).
- **Resuming.** Once `quests:import` succeeded `import` writes `batch-N/imported`. If the export or its commit then
  fails (hs-control exporting with `hs_quests_git` held past 30 s, a git error), `import N` again finds the marker,
  checks the database still holds exactly `after`, and resumes at the export and commit (the repository may hold the
  failed commit's files uncommitted; the export commits them). `revert N` does the same with `batch-N/revert/imported`.
- **Audit.** `quests:import` (every caller, not only Q8) writes one `quest_data.import` row to `hs_audit_log` per
  draft it adds, changes or deletes (target `hs_quest` `{"name":"..."}`, before and after canonical JSON, source
  `cli-local`, who `quests:import (<user>)`) and one `quests.import` row with the counts, in the import's transaction
  (section 9; the gap was Q1's). Scripts get no row of their own: their history is the repository's commits.
- **Smoke.** Each batch writes `smoke.quest`: up to 4 NPCs per zone (60 per batch) whose say became data and whose
  hail is sure to be answered by a rule without conditions and with speech only, each `hail NAME` and
  `expect-chat` a plain piece of the reply, played with `#gm on` (an NPC in combat does not answer, and a
  city's guards attack a character of the wrong faction: found live in cabwest, batch 3). `q8_live.sh` plays it before the import (the Lua) and after
  `q8_apply.quest` (`#content apply`, `#reload quest global`; the data) and `batches.py compare` requires every check
  that passed before to pass after. NPCs that are not up fail on both sides. The before run must be a baseline or
  nothing is imported (`batches.py baseline`): it finished (`QUEST SUMMARY`) and answered at least `MIN_PASS` hails
  (default 1, and a quarter of the batch's hails); `compare` also fails a before log that did not finish or passed
  nothing. Folders that are no zone (`global/`, `plugins/`, `lua_modules/`, `mods/`, `bots/`) get no hails, as a
  `zone global` step can never be answered (a `global/<npc>.lua` answers wherever that NPC spawns); the batch report,
  `status.json` (`smoke_skipped`) and a comment in `smoke.quest` count the NPCs left out. They are checked offline
  only (`diff` and `check`). A batch with no hails at all says so and passes on the offline gates alone.
- **Offline rehearsal** (`q8_offline.sh` on a copy of `quests-git` at `9f85f70` with `/server/quests/.tests`, 32
  threads, 10 minutes): all 16 batches pass every gate; 3,443 scripts converted (1,894 entirely data), 1 put back
  (`crescent/Blacktalon_Teel-qa.lua`, as in 11.3); `diff` 62,882 cases, 0 differences; `check` 2,100 converted
  scripts with recorded traces, 20,922 cases, 7 scripts failing some Perl-recorded case before and after alike; 536
  smoke hails (537 before the review fix that leaves `global/` out: batch 6 has 1 `global/` NPC not hailed). Rerun
  after the review fixes: the same numbers, 349 s. The reference checks (`quest-data:check` with the database) and everything in game are not rehearsed.
- **Owner's answers.** `plugin.try_tome_handins` trade handlers stay Lua with the call (answer 29; the converter
  already refuses them, 11.3), and the handlers reading nil qglobal globals stay as they are (answer 30, a separate
  fix): the converter refuses both, so no batch changes them. Each batch report counts the tome handlers it left.
- **Revert.** `q8_batch.sh revert N` applies the reverse of batch N's commit (its files only) to an export of
  `quest_scripts`, imports it (`--expect=REPO`) and commits "Revert Q8 batch N"; then `#content apply` (the removed
  drafts become tombstones) and `#reload quest global` (`REVERT=1 q8_live.sh ... N` does both and checks the Lua
  answers the hails as the data did). It refuses when `quest_scripts` is not what the repository holds or the batch's
  files changed since. Only the batch's files change, so quest edits published since (in other files) stay.
  Everything at once: `q8_batch.sh revert-all` reverts every imported batch not reverted yet, the most recently
  imported first, each as `revert N`; then `#content apply` and `#reload quest global` once. **Not** by importing the
  tree of `batch-1/base_commit`: `quests:import` makes the database match a folder exactly, so that would also undo
  every quest edit published since batch 1 was prepared (and commit their loss as the revert). If a batch's files
  were edited after its import, its revert refuses (the reverse patch no longer applies): revert that file by hand
  (`git -C REPO log -- FILE`), then run `revert-all` again.
- **Probes after Q8.** With `QUESTS` set to the quests repository, `data_probe.py` takes Tillin's and Aenia's
  converted drafts and stubs from it (they are `lua2data.py`'s output already; `v1`, `v2` and `bad` print the same
  SQL as from the stock Lua) and `remove` puts the converted drafts back instead of the Lua; `data_npcs.sh` then
  expects the stub's `data_name` after its cleanup.

Live, per batch (the integrator; test server container `hailstorm-server`, world from `/server`):

```sh
docker exec hailstorm-server sh /src/.worktrees/step4/utils/quests/convert/q8_batch.sh plan       # once
docker exec hailstorm-server sh /src/.worktrees/step4/utils/quests/convert/q8_batch.sh prepare 1  # gates, offline
# review /server/q8/batch-1/report.txt (and git diff --no-index before after), then on the host:
Q8_DIR=~/Documents/github/hailstorm-server/test-server/runtime/q8 \
	utils/quests/smoke/q8_live.sh HOST USER PASS CHAR 1    # hails, import + commit + check, apply, hails again
```

then the wave's smoke runs (`utils/content_feed/smoke`, `utils/quests/smoke` with `QUESTS=.../quests-git`,
`utils/addons/smoke`). If `import` stopped after its `quests:import` (the export or commit failed), `q8_batch.sh
import N` again resumes it; then `#content apply`, `#reload quest global` and the hails by hand. `utils/quests/convert/tests/q8_offline.sh /server/quests-git /server/quests/.tests OUT`
rehearses every batch offline.

### 11.8 Slice 9 as built

Files: `common/quest_data_edit.{h,cpp}` (`BaseHash`, `ParseBase`, `PlanEdit`, `EditStore` with its SQL store, `Edit`,
the audit entries, `QuestTable`/`RegisterQuestTable`), `common/quest_data_store.{h,cpp}` (the database functions take
`DBcore&`, so the document hooks can call them on the publish's connection), `common/database/script_store.cpp`
(`quest_data.import` rows), `world/cli/cli_quest_data.cpp` (`quest-data:put`, `quest-data:delete`; `get` prints
`BaseHash`), `hs-control/main.cpp` (registers the descriptor at start), `hsctl/main.cpp` (`cs doc`; `content get` of a
document prints it as it is); tests `tests/quest_data_edit_test.h` (an edit store in memory: stale hash, round trip,
audit in the transaction, delete, the descriptor's hooks, write order and journal keys beside an item row, a publish's
write loop with an item and a quest written all or nothing and the quest hooks inside the caller's transaction, broken
drafts, the review rule); live `utils/quests/smoke/quest_data_put.sh` (world CLI) and `utils/control/smoke/quest_data_cs.sh` (hs-control).

Where it differs from or adds to section 9:

- **`--base` is required**: `HASH` (64 hex digits, as `quest-data:get` prints) or `new` (no quest of that name may
  exist). `put FILE|-` (`-`: the standard input); `--by` sets `updated_by` and the audit's `admin_name` (default
  `quest-data:put (<$USER>)`). Exit 0 written or unchanged (it prints the new `base_hash`), 1 refused or failed, 2
  usage, **3 a stale base**. Structure only is checked (Q1's `Parse`); `quest-data:check` compiles, and the apply or
  publish refuses what does not compile.
- **`quest-data:delete NAME --base=HASH`** was added (the design names `DeleteDraft` and the `quest_data.delete` action
  but no command).
- **One transaction**: `GET_LOCK('hs_content_publish', 10)`, a strict transaction that checks the session still holds
  the lock, the draft read `FOR UPDATE`, the base check, `WriteDraft` (then the draft is read back and must equal the
  document) or `DeleteDraft`, the `hs_audit_log` row (source `cli-local`, target `hs_quest`/name, before and after the
  canonical JSON, NULL when absent), commit. A put of the document the draft already holds writes nothing and no audit
  row ("unchanged"). The tables (drafts and audit) are made before the transaction.
- **`quests:import`** writes one `quest_data.import` row per quest it adds, changes or removes, in its transaction
  (Q8 and Q9 both built this; merged as Q8's `ScriptStore::DraftAudit`, which builds its rows with Q9's
  `ImportAuditEntry`: target `hs_quest` `{"name":"..."}`, the change sets' key, not the bare name `quest-data:put`
  uses; plus Q8's one `quests.import` row; section 11.7). With the first `quests:import` after Q8's bulk conversion
  that is one row per converted quest.
- **The descriptor**: `hs_quest`, section `quests`, key `name`, label `name`, order 100 (inserted after the items and
  spells of the same change set, deleted before them), `journal_domain` 22 (its rows are the change set's own journal
  keys, not direct edits). Not a scripts table: `changes.edit` drafts it, no `quests.edit` (the data runs no Lua), and
  the review rule applies as to any content row. Its `canonical` hook refuses a document that is not a quest or names
  another quest than the key; `read` is `GetDraft` (`FOR UPDATE` when the publish asks); `write` and `remove` are
  `WriteDraft` (with `updated_by` `hs-control`: the hook has no actor, the `changeset.row` audit rows name the admin)
  and `DeleteDraft` (an error when the quest is gone).
- **hsctl**: `cs doc ID TABLE KEY FILE [--base HASH]` puts a whole document row (insert or update by whether the key
  exists); `cs set` stays for column rows (a partial row is refused for documents).
- **A broken draft** (a quest whose rows make no document: an older build, a hand edit; `ReadDraftsEach` puts it in
  `broken` and domain 22's validate refuses every apply and publish while it is there) can still be fixed through the
  contract. `GetDraft` with its `broken` argument finds it, and the edit store and the `read` hook read it as
  `BrokenDocument`, `{"broken":"<why>","name":"<name>"}` (jsoncpp, keys sorted), which is no quest document.
  `quest-data:get NAME` fails (exit 1) and prints the reason and that document's `base_hash`;
  `quest-data:put FILE --base=<it>` replaces the draft and `quest-data:delete NAME --base=<it>` removes it, audited
  with the broken document as before. A change set row sees the same hash (`content get` shows the broken document),
  so an update or delete based on it is published as usual. The hash follows the reason's text: rows broken in another
  way, or a build that words the reason differently, give another hash (re-read with `get`). A change set that removed
  or replaced a broken draft cannot be reverted to it (the broken document is refused as a request's document).
- **A read outside a transaction** (`GET content/hs_quest/row`) reads six tables one after the other; a publish
  committing between them can give a mix whose hash matches nothing, and a change set based on it is then refused at
  publish (409), never written wrong.

### Live test (slice 9)

`utils/quests/smoke/quest_data_put.sh`, from the server folder (`WORLD=`, `SQL=` for the content database,
`AUDIT_SQL=` for the database holding `hs_audit_log`): put new, get, check, put back unchanged, stale base (exit 3),
`new` on an existing quest, a bad document, update, the audit rows' before and after hashes, the lock held (10 s,
refused), a draft write refused by a trigger (no audit row) and an audit row refused by a trigger (draft unchanged),
delete, a broken draft repaired and removed on the hash `get` printed for it (`SQL`), and, only with `Q9_IMPORT=1`
on a quiet test server, `quests:import`'s rows: that step imports the whole quests content twice (a folder with the
probe, then the export before it), which would revert a script or draft someone else changed meanwhile, so it
re-exports and compares before each import and stops, keeping its folders, when the content changed.
`utils/control/smoke/quest_data_cs.sh` (hs-control running, `auth.sh` run once):
a developer's quest change set submitted, refused to the developer's approve, approved and published by the owner;
`content get` and `quest-data:get` agree on the hash; a stale put (409) and a publish whose draft changed underneath
(409); an item and a quest published together, and a pair refused together (the quest names a missing item); all
reverted.

### 11.9 Wave 7 loose ends (step 4 wave 8, slice W7F)

Verification of the fully converted test server (all 16 Q8 batches imported and applied), and the causes of what
failed, fixed. Files: `utils/quests/smoke/w7f_verify.sh` (runs it all), `char_check.py`, `w7f_rehail.quest`,
`w7f_death.quest.in`, `w7f_restore.quest`; `common/hs_death_exp.h`, `zone/attack.cpp`, `zone/client_process.cpp`,
`zone/client.cpp`, `zone/lua_client.{h,cpp}`;
tests `tests/death_exp_test.h`, `tests/lua_client_api_test.h`.

- **Offline, done:** `data_probe.py` (every stage) on `quests-git` at Q8 batch 16 (`4e3759f`) takes Tillin's and
  Aenia's converted drafts and stubs as 11.7 says (their files have not changed since batch 1), so `data_live.sh`
  and `data_npcs.sh` need no change for the full conversion. The batch-16 apply took about 4 s with every converted
  quest validated, inside the probes' waits.
- **Q8's smoke logs, read again:** in batches 3, 6, 7 and 10 one check passed before and failed after (Harbinger
  Glosk, Captain Silverwind, Captain Ashlan, Shera Banneth). Their quest data reads right; Glosk and Ashlan
  (fighting orcs) looked like pathing or combat in the logs, and so did Silverwind and Shera. **Observed live (wave 8
  integration, 2026-12-13):** `w7f_rehail.quest` passed 10 of 10: Glosk answers his hail ("halts his chanting") with
  no `GetItemAt` error on approach, Silverwind, Ashlan in highpass and Shera Banneth each answer theirs, so all four
  were the batches' one try missing, not their data. Under it
  was a real break the comparison could not see because it failed on both sides: `plugin.check_hasitem` (133
  quests) and `global/items/CHRMFewContainers` call `client:GetItemAt` / `GetAugmentAt`, which the Perl API had for
  clients but Lua only for bots, so every call raised "attempt to call a nil value (method 'GetItemAt')". pl2lua's
  signature table is by method name, not class, and the runner's mock answers any `GetItemAt`, so neither caught it.
  **Fixed** in the server: `Lua_Client::GetItemAt` and `GetAugmentAt` (as the bot's; a null ItemInst when the slot or
  augment is empty, which `P.t` reads as false). No quest changes. `LuaClientApiTest` checks they stay bound.
- **Hailtest's level 1 death (wave 7) was a server bug**, not bad character data: `Client::Death` read the
  experience into an `int32`. From level 90 on it is above `INT32_MAX` (level 100 starts at 3,007,926,784), so it
  went negative, every loss was "more than we have", the experience became 1 and `SetEXP` set level 1. Stock EQEmu
  has the same code (servers below level 90 never see it). **Fixed** with 64-bit arithmetic in
  `common/hs_death_exp.h` (`DeathExpAfterLoss`, `DeathLossKeepingLevel`, `DeathRezExp` for the corpse's int32); the
  stock rules are otherwise unchanged (a loss of more than all of it still leaves 1). The resurrection had the same
  cause (found in review): `OPRezzAnswer` (`zone/client_process.cpp`) added the rez experience in float and cast to
  `int`, out of range from level 90 (INT_MIN on x86-64), so SetEXP stored 2,147,483,648, below level 90's start,
  and the next experience change dropped the character to level 89. `RezExpAfter` adds it in 64 bits (percent of
  the corpse's experience, capped at the profile's uint32), also used by `Client::SummonAndRezzAllCorpses`'s 100%.
  `DeathExpTest`.
- **Hailtest's state, observed live (wave 8 integration):** `char_check.py Hailtest --level=100` passed before and
  after the run: level 100, experience 3,007,926,784 (level 100's start, as `#level 100` sets it; 3,007,954,084
  after the run's kills), 20 worn items that fit level, class and race, 3 corpses and none holding items (the
  PoNightmare gear had been recovered). The death step, with a throwaway character made for it: killed at level 100
  by a level 100 NPC with the stock rules (no `DeathKeepLevel`, `LevelBasedEXPMods` on), it ended at level 99 with
  experience 3,001,260,118, inside level 99 and above `INT32_MAX` (before the fix: level 1). The resurrection below
  100% was not run live (no cleric); `DeathExpTest::RezBackTest` covers it.
- **Not a server issue:** playprobe's `hail NAME` can pick `NAME`s pet` (batch 3, Jahsohn Aksot), a spawn whose name
  starts with the NPC's: reported for the client side (N8cC), left out of `w7f_rehail.quest`.

### Live test (W7F)

With the zone built from this slice deployed (`hst-build-wt` and the test server's bin as usual), on the host:

```sh
QUESTS=~/Documents/github/hailstorm-server/test-server/runtime/quests-git \
MARIADB='docker exec -i <db-container> mariadb -u<user> -p<pass> <db>' PLAYPROBE=<content-feed build>/playprobe \
DEATH_CHAR=<a throwaway GM character of USER> \
	utils/quests/smoke/w7f_verify.sh HOST USER PASS Hailtest
```

then the usual smoke suites. `DEATH_CHAR` is optional (step 4 kills it at level 100 by an NPC; `char_check.py
--died-at=100` prints the death rules from `rule_values` and expects the level they give: 99 with the stock rules,
100 with `Character:DeathKeepLevel`, 2 to 100 with `UseDeathExpLossMult` or `Zone:LevelBasedEXPMods`; before the fix
it ended at level 1). A resurrection below 100% at level 100 is checked by hand (the next paragraph).

Rez check (manual, optional, with `DEATH_CHAR` after the death step and before `w7f_restore.quest`): a cleric casts
a rez below 100% (Resurrection 90%, Reviviscence 96%) on the corpse and the character accepts; `char_check.py
DEATH_CHAR --died-at=100 --worn=0` must still pass (before the fix the exp became 2,147,483,648). A WARN for a corpse with items is not a failure: get the gear back
(`#corpse` in PoNightmare) and run `char_check.py Hailtest` again.

## 12. Risks

1. **Behaviour drift.** A rule could behave differently from the Lua it replaced in a case nobody generated. Mitigation: the converter keeps only scripts with zero differences on the union of cases, run on both sides with the same mock state; boundary cases come from the data; the Perl-recorded traces are a second check.
2. **The runner is a model.** `runner.lua`'s `CheckHandin` (`:198`) imitates `NPC::CheckHandin`; a difference would pass both sides wrongly. Mitigation: the live tests run real hand-ins; the engine calls the real `quest.handin`.
3. **Apply time.** Compiling all quests adds to the apply, now on world's worker (content-registry.md section 4), so logins are not stalled, but a GM waits longer. Mitigation: slice 5 measures; reuse unchanged bodies (5.6).
4. **Clients see version bumps for quest-only changes.** Every quest apply sends a notice and an empty delta to every feed client. Small; listed so nobody is surprised.
5. **Two places for one NPC.** A quest is a script plus data. Mitigation: the stub names the data in its first line, the editor shows both, `#questdata` shows which data a targeted NPC runs.
6. **Hooks are checked only in the zone.** A rule naming a missing hook is found at script load. Mitigation: editor warning from a scan of the script; the zone error names quest and hook.
7. **Content modules.** `form = client` actions call `lua_modules/client_ext.lua` methods; deleting that module breaks them (as it would break the scripts today).
8. **Git churn.** The bulk conversion rewrites about 3,100 scripts once. Batches by zone keep reviews readable.
9. **Found while measuring (pre-existing, not caused by this design):** about 37 Perl-converted quests read Perl's exported qglobal scalars as bare Lua globals, which are always nil in Lua (for example `qeynos2/Tomer_Instogle.lua`: `if P.n(FindTomer) == 1`; the quest sets `FindTomer` with `quest.targlobal`). The Perl test runner did not export them either, so the recorded tests agree with the broken Lua. The converter refuses these handlers; they need their own fix (read `P.qglobals(e)["FindTomer"]`).
10. **Depends on two designs not built yet.** Publishing needs the registry's worker apply, server-only domains and swap point; history needs its slice 6; the editor contract needs management.md's audit and change sets. If the registry slips, slices 1-4 still stand and can be used offline (convert, check, test) but nothing goes live.
11. **Step 5.** Several zone threads in one host would each query and compile the same bodies, on the zone thread. Step 5 moves this to the host: one immutable map `name -> {hash, body}` per content version, loaded by a host worker when the version arrives (one read for all of the host's zones), handed to each zone thread as a `shared_ptr`; each thread only runs `D.prepare` on text it is given, and swaps at its own tick boundary. A zone moved between hosts carries `set_id` and version; the target host loads that version's map, or the current one with the set-change path of 4.3. The regex cache is already per thread (section 6). Undo and rollback are new versions (5.5), so a moved zone never needs an old version's data that the host cannot read.

## 13. Open questions for the project owner

1. Publish quest data with `#content apply` (this design: one change set for all content), or with its own command (`#quest apply`) so quest writers cannot publish spell edits by accident? (With hs-control, permissions per change set row already separate them; the question is about the GM command.)
2. Bulk-convert in step 4 (slice 8), or convert only when an editor opens a quest? Bulk conversion makes the Find window and "who gives item X" complete; it also rewrites about 3,100 scripts.
3. Keep the old API spellings (`form`) for exact behaviour, or normalise to one spelling per action and accept the small changes (illusioned players' faction, `GiveCash`'s message vs `CashReward`'s)?
4. Should data-only NPCs count in the Find window before the native answer of hailstone-native.md exists? `hailstone.lua` greps for `event_say`/`event_trade` and would miss a one-line `quest.data` stub, so bulk conversion (slice 8) before that slice hides converted NPCs from the Find window on servers still using the script. Either order slice 8 after it, or teach `hailstone.lua` the stub (a change in the client repository).
5. `plugin.try_tome_handins` (162 scripts): `NPC::CheckHandin` already trains discipline tomes for guildmasters (`zone/npc.cpp:4433-4468`). Drop the plugin call in converted quests (they become data), or keep it as a hook?
6. Fix the 37 quests that read nil qglobal globals (risk 9) as part of this slice, or separately?
7. Add a "give money" verb to playprobe for a live money hand-in test? It is a change in the client repository's tools; if approved it is built in hailstone-native.md N0 with the other step 4 verbs.
8. ~~Accept the shared domain table~~ Resolved: quests = 22 in the shared table of step4-plan.md, built by N1; content-registry.md section 5 points at it. Only the owner's confirmation of step4-plan.md remains.
9. ~~Resolved~~ by owner's answer 29 (step4-plan.md section 5: kept as a hook, "so converted quests behave exactly as today"): the 92 trade handlers that call it stay Lua and keep the call; no quest-level trade hook is added in step 4. The original question: owner's answer 29 (`plugin.try_tome_handins` kept as a hook) cannot be met with the current format: a hook belongs to a rule, and a rule runs only on its own hand-in, while the plugin runs after every trade. Add a quest-level trade hook (`trade_hook`, run after the rules and before the items are given back) to the format, compiler and engine in a later slice, so the 92 trade handlers can convert in slice 8; or accept that they stay Lua. Until then they stay Lua (11.3).

## 14. Changes after review

- Domain 16 collided with the registry's items; quests are 22, from one table in `common/content_feed.h` (5.1). Section 5 now uses the registry's worker apply, hashed rows, history and commands, and says what lands first.
- Compile and validation moved out of `ReadSource` into the post-`Plan` validation, so a bad quest at boot no longer switches the client feed off (5.3).
- The zone tracks the set id; a set change, a lower version or a version without names rereads every loaded name (4.3).
- Quest tables prepare at the version message and swap at the registry's swap point, with `Taken ok = 0` on failure (4.3).
- One quest is one change set row and one history row (its canonical JSON); `restore` rewrites the five tables; draft writes are audited; `rev` replaced by `base_hash`; rollback is the registry's (3.1, 5.5, 9).
- Live tests: underscore names, `#reload quest global`, one-line chat checks, a v2 reward v1 never gives, a data marker so the old Lua cannot pass, and Aenia's old reply checked after the refused apply (11).
- `hs_quest_published` is reconciled at every apply and drift is shown in `#content status`; server-only rows are not withheld or marked `resend` (5.3, 5.4).
- Hooks of `hs_perl` scripts are wrapped with `P.handlers` (3.8).
- Limits: say forms 999 bytes, `message` 4,095, hand-in rows 4, warning for more than 4 non-stackable items (6).
- `HANDIN and cond` converts to `cond_when = after`; `diff` runs data cases on both sides with the same mock state (4.2, 7, 8).
- `cash_random` action added, so Tillin converts; probe drafts say which parts are hand-written (3.5, 11).
- perlre cache made thread-local and capped, input capped (6, risk 11).
- Zone reads batched at load; step 5 host cache (4.3, risk 11).
- `quest.data` limited to NPC packages (3.8).
- The "corrupted row cannot call anything" claim is dropped; the content DB is trusted, and the body hash is checked before load (3.7).
