-- hs_quest_data: the quest data engine (docs/server/quest-data.md section 4). Runs the compiled form world
-- publishes (common/quest_data_compile.h, format 1) through the same quest.*, eq.* and client calls the Lua quests
-- made. Built into the zone (zone/lua/hs_quest_data.lua, preloaded as "hs_quest_data"); the quest test runner
-- (utils/quests/runner/runner.lua) runs this same file.
--
--   D.attach(name, env, hooks)  quest.data: install event_say / event_trade in a script's env, check its hooks
--   D.prepare(changes)          {name = body | false}: load every body; all or nothing; nothing swaps yet
--   D.commit()                  swap the staged tables in and edit every attached env to match
--   D.discard()                 drop the staged tables
--   D.check(env)                after the script has run: its say/trade still the data's (true | nil, why)
--   D.say(q, e, hooks)          run a compiled quest's say rules (3.3)
--   D.trade(q, e, hooks)        run its trade rules (4.2)
local D = {}

D.quests = {}   -- name -> compiled table
D.staged = nil  -- name -> compiled table | false, from D.prepare, waiting for D.commit
D.attached = {} -- name -> weak-keyed set: env -> hooks
D.ours = setmetatable({}, { __mode = "k" }) -- handler closures the engine made -> quest name

-- D.log(text): engine notices (a Lua handler kept over data rules, a hook missing after a change). The zone points it
-- at its log; until then they are kept in D.logged (the last 100).
D.logged = {}
function D.log(text)
	D.logged[#D.logged + 1] = text
	if #D.logged > 100 then table.remove(D.logged, 1) end
end

-- D.trace(name, event, text), when set: which rule fired, or why none did (#questdata trace, quest-data.md 4.4)
D.trace = nil

local EVENTS = { { "say", "event_say" }, { "trade", "event_trade" } }

---------------------------------------------------------------------------------------------------------------------
-- values as the converted quests saw them (zone/lua/hs_perl.lua P.s and P.n)

local function as_text(v)
	if v == nil or v == false then return "" end
	if v == true then return "1" end
	return tostring(v)
end

local function as_number(v)
	local t = type(v)
	if t == "number" then return v end
	if v == nil or v == false then return 0 end
	if v == true then return 1 end
	if t == "string" then
		local n = tonumber(v)
		if n then return n end
		local lead = v:match("^%s*([-+]?%d*%.?%d+[eE][-+]?%d+)") or v:match("^%s*([-+]?%d*%.?%d+)") or v:match("^%s*([-+]?%d+)")
		return lead and tonumber(lead) or 0
	end
	return 0
end

local compare = {
	eq = function(a, b) return a == b end,
	ne = function(a, b) return a ~= b end,
	lt = function(a, b) return a < b end,
	le = function(a, b) return a <= b end,
	gt = function(a, b) return a > b end,
	ge = function(a, b) return a >= b end,
}

local function cmp_number(op, a, b)
	local f = compare[op]
	if not f then error("unknown op " .. tostring(op), 0) end
	return f(as_number(a), as_number(b))
end

-- eq and ne compare text (P.s), the others numbers (P.n): qglobals and buckets are text
local function cmp_mixed(op, a, b)
	if op == "eq" then return as_text(a) == as_text(b) end
	if op == "ne" then return as_text(a) ~= as_text(b) end
	return cmp_number(op, a, b)
end

local function truthy(v)
	return v ~= nil and v ~= false and v ~= 0
end

---------------------------------------------------------------------------------------------------------------------
-- one event: the event table, the hooks, the qglobals read once (as P.qglobals)

local function qglobals(ctx)
	if ctx.qglobals == nil then
		local e = ctx.e
		ctx.qglobals = eq.get_qglobals(e.self, e.other) or {}
	end
	return ctx.qglobals
end

local function hook(ctx, name)
	local f = ctx.hooks and ctx.hooks[name]
	if type(f) ~= "function" then
		error(string.format("quest data %s: hook %s is missing", ctx.name, name), 0)
	end
	return f
end

---------------------------------------------------------------------------------------------------------------------
-- conditions (3.4)

local conditions = {}

function conditions.faction(c, ctx)
	local e = ctx.e
	local level
	if c.form == "client" then
		level = e.other:GetFaction(e.self)
	else
		level = quest.faction_level()
	end
	return cmp_number(c.op, level, c.level) -- no faction (nil) compares as 0
end

function conditions.level(c, ctx) return cmp_number(c.op, ctx.e.other:GetLevel(), c.value) end
function conditions.class(c, ctx) return cmp_number(c.op, ctx.e.other:GetClass(), c.class) end
function conditions.deity(c, ctx) return cmp_number(c.op, ctx.e.other:GetDeity(), c.deity) end

function conditions.race(c, ctx)
	local other = ctx.e.other
	local race = c.form == "base" and other:GetBaseRace() or other:GetRace()
	return cmp_number(c.op, race, c.race)
end

function conditions.gm(c, ctx)
	local gm = ctx.e.other:GetGM()
	return (gm == true or gm == 1) == (c.value == true)
end

function conditions.qglobal(c, ctx)
	local v = qglobals(ctx)[c.name]
	if c.op == "set" then return v ~= nil end
	if c.op == "unset" then return v == nil end
	return cmp_mixed(c.op, v, c.value)
end

function conditions.bucket(c, ctx)
	return cmp_mixed(c.op, ctx.e.other:GetBucket(c.key), c.value)
end

function conditions.task_active(c, ctx) return truthy(ctx.e.other:IsTaskActive(c.task)) end
function conditions.task_activity(c, ctx) return truthy(ctx.e.other:IsTaskActivityActive(c.task, c.activity)) end
function conditions.spell_scribed(c, ctx) return truthy(ctx.e.other:HasSpellScribed(c.spell)) end

function conditions.hook(c, ctx)
	local result = hook(ctx, c.name)(ctx.e)
	return result ~= nil and result ~= false
end

-- all must hold, tested in order, stopping at the first false (Lua's `and`); nil and the failing index
local function conditions_hold(list, ctx)
	for i, c in ipairs(list) do
		local f = conditions[c[1]]
		if not f then error("unknown condition " .. tostring(c[1]), 0) end
		local ok = f(c, ctx)
		if c["not"] then ok = not ok end
		if not ok then return false, i end
	end
	return true
end

---------------------------------------------------------------------------------------------------------------------
-- reply templates (3.6)

local function render(pieces, e)
	local out = {}
	for i, p in ipairs(pieces) do
		if type(p) == "string" then
			out[i] = p
		else
			local token = p[1]
			if token == "name" then
				out[i] = e.other:GetName()
			elseif token == "cleanname" then
				out[i] = e.other:GetCleanName()
			elseif token == "race" then
				out[i] = e.other:GetRaceName()
			elseif token == "class" then
				out[i] = e.other:GetClassName()
			elseif token == "npc" then
				out[i] = e.self:GetCleanName()
			elseif token == "link" or token == "silent" then
				local silent = token == "silent"
				if p[3] ~= nil then
					out[i] = eq.say_link(p[2], silent, p[3])
				elseif silent then
					out[i] = eq.say_link(p[2], true)
				else
					out[i] = eq.say_link(p[2])
				end
			else
				error("unknown template token " .. tostring(token), 0)
			end
			out[i] = as_text(out[i])
		end
	end
	return table.concat(out)
end

---------------------------------------------------------------------------------------------------------------------
-- actions (3.5)

local actions = {}

local say_forms = {
	say = function(e, text) e.self:Say(text) end,
	quest_say = function(_, text) quest.say(text) end,
	emote = function(e, text) e.self:Emote(text) end,
	quest_emote = function(_, text) quest.emote(text) end,
	shout = function(e, text) e.self:Shout(text) end,
	me = function(_, text) quest.me(text) end,
}

function actions.say(a, ctx)
	local e = ctx.e
	local text = render(a.t, e)
	if a.form == "message" then
		e.other:Message(a.color, text)
		return
	end
	local f = say_forms[a.form]
	if not f then error("unknown say form " .. tostring(a.form), 0) end
	f(e, text)
end

function actions.item(a, ctx)
	if a.form == "client" then
		if a.charges ~= nil then ctx.e.other:SummonItem(a.item, a.charges) else ctx.e.other:SummonItem(a.item) end
	else
		if a.charges ~= nil then quest.summonitem(a.item, a.charges) else quest.summonitem(a.item) end
	end
end

function actions.item_random(a)
	quest.summonitem(quest.ChooseRandom(table.unpack(a.items)))
end

function actions.exp(a, ctx) ctx.e.other:AddEXP(a.amount) end

local function give_cash(form, e, copper, silver, gold, platinum)
	if form == "client" then
		e.other:GiveCash(copper, silver, gold, platinum)
	else
		quest.givecash(copper, silver, gold, platinum)
	end
end

function actions.cash(a, ctx)
	give_cash(a.form, ctx.e, a.copper, a.silver, a.gold, a.platinum)
end

-- each coin 1 to its maximum, 0 where the maximum is 0; drawn copper first, as GiveCash(math.random(c), ...) did
function actions.cash_random(a, ctx)
	local function draw(max) if max > 0 then return math.random(max) end return 0 end
	local copper = draw(a.copper)
	local silver = draw(a.silver)
	local gold = draw(a.gold)
	local platinum = draw(a.platinum)
	give_cash(a.form, ctx.e, copper, silver, gold, platinum)
end

function actions.faction(a, ctx)
	if a.form == "client" then
		ctx.e.other:Faction(a.faction, a.value, a.temp)
	else
		quest.faction(a.faction, a.value, a.temp)
	end
end

function actions.ding(_, ctx) ctx.e.other:SendSound() end

function actions.quest_reward(a, ctx)
	local reward = {}
	for _, k in ipairs({ "copper", "silver", "gold", "platinum", "exp" }) do
		if a[k] ~= nil then reward[k] = a[k] end
	end
	if a.item ~= nil then reward.itemid = a.item end
	ctx.e.other:QuestReward(ctx.e.self, reward)
end

function actions.spell(a, ctx)
	if a.form == "selfcast" then
		quest.selfcast(a.spell)
	else
		ctx.e.self:CastSpell(a.spell, ctx.e.other:GetID())
	end
end

function actions.qglobal_set(a, ctx)
	local e = ctx.e
	if a.form == "tar" then
		local npc = a.npc == "self" and e.self:GetNPCTypeID() or a.npc
		local char = a.char == "self" and e.other:CharacterID() or a.char
		local zone = a.zone == "self" and eq.get_zone_id() or a.zone
		quest.targlobal(a.name, as_text(a.value), a.duration, npc, char, zone)
	else
		quest.setglobal(a.name, as_text(a.value), a.options, a.duration)
	end
end

function actions.qglobal_delete(a) quest.delglobal(a.name) end

function actions.bucket_set(a, ctx)
	if a.expires ~= nil then
		ctx.e.other:SetBucket(a.key, as_text(a.value), a.expires)
	else
		ctx.e.other:SetBucket(a.key, as_text(a.value))
	end
end

function actions.bucket_delete(a, ctx) ctx.e.other:DeleteBucket(a.key) end
function actions.task_assign(a, ctx) ctx.e.other:AssignTask(a.task) end
function actions.task_update(a, ctx) ctx.e.other:UpdateTaskActivity(a.task, a.activity, a.count) end

function actions.signal(a)
	if a.delay ~= nil then eq.signal(a.npc_type, a.signal, a.delay) else eq.signal(a.npc_type, a.signal) end
end

function actions.depop(a)
	if a.form == "timer" then eq.depop_with_timer() else eq.depop() end
end

function actions.spawn(a)
	if a.form == "unique" then
		eq.unique_spawn(a.npc_type, a.grid, 0, a.x, a.y, a.z, a.heading)
	else
		eq.spawn2(a.npc_type, a.grid, 0, a.x, a.y, a.z, a.heading)
	end
end

function actions.timer(a)
	eq.set_timer(a.name, math.tointeger(math.floor(a.seconds * 1000 + 0.5)))
end

function actions.hook(a, ctx) hook(ctx, a.name)(ctx.e) end

local function run_actions(list, ctx)
	for _, a in ipairs(list) do
		local f = actions[a[1]]
		if not f then error("unknown action " .. tostring(a[1]), 0) end
		f(a, ctx)
	end
end

---------------------------------------------------------------------------------------------------------------------
-- say (3.3) and trade (4.2)

local function keyword_matches(kw, message, lower)
	local tag, text = kw[1], kw[2]
	if tag == "c" then
		return lower:find(text, 1, true) ~= nil
	elseif tag == "p" then
		return message:find(text) ~= nil
	elseif tag == "r" then
		return perlre.match(message, text, "i") ~= nil
	end
	error("unknown keyword match " .. tostring(tag), 0)
end

local function keywords_match(list, message, lower)
	if #list == 0 then return true end
	for _, kw in ipairs(list) do
		if keyword_matches(kw, message, lower) then return true end
	end
	return false
end

local function trace(q, event, text)
	if D.trace then D.trace(q.name, event, text) end
end

function D.say(q, e, hooks)
	local ctx = { e = e, hooks = hooks, name = q.name }
	local message = as_text(e.message)
	local lower = message:lower()
	local fired = false
	for i, r in ipairs(q.say) do
		if keywords_match(r.kw, message, lower) then
			local ok, failed = conditions_hold(r.cond, ctx)
			if ok then
				trace(q, "say", "rule " .. i .. " fired")
				fired = true
				run_actions(r.act, ctx)
				if r.stop then return end
			else
				trace(q, "say", "rule " .. i .. ": condition " .. failed .. " is false")
			end
		end
	end
	if not fired then trace(q, "say", "no rule matched") end
end

function D.trade(q, e, hooks)
	local ctx = { e = e, hooks = hooks, name = q.name }
	local fired = false
	for i, r in ipairs(q.trade) do
		local ok, failed = true, nil
		if r.when ~= "after" then
			ok, failed = conditions_hold(r.cond, ctx)
			if not ok then trace(q, "trade", "rule " .. i .. ": condition " .. failed .. " is false (items kept)") end
		end
		if ok then
			local required = {}
			for id, count in pairs(r.items) do required[id] = count end
			local m = r.money
			if m[1] ~= 0 then required.platinum = m[1] end
			if m[2] ~= 0 then required.gold = m[2] end
			if m[3] ~= 0 then required.silver = m[3] end
			if m[4] ~= 0 then required.copper = m[4] end
			if not quest.handin(required) then
				ok = false
				trace(q, "trade", "rule " .. i .. ": hand-in does not match")
			end
		end
		if ok and r.when == "after" then
			ok, failed = conditions_hold(r.cond, ctx)
			if not ok then trace(q, "trade", "rule " .. i .. ": condition " .. failed .. " is false (items used)") end
		end
		if ok then
			trace(q, "trade", "rule " .. i .. " fired")
			fired = true
			run_actions(r.act, ctx)
			if r.stop then break end
		end
	end
	if not fired then trace(q, "trade", "no rule matched") end
	if q.return_items == "always" then
		e.self:ReturnHandinItems(e.other)
	end
end

---------------------------------------------------------------------------------------------------------------------
-- attaching to scripts, and live changes (3.8, 4.3)

local logged_kept = setmetatable({}, { __mode = "k" }) -- env -> {event = true}: "Lua handler kept" logged once

local function has_rules(q, event)
	return q ~= nil and #q[event] > 0
end

local function make_handler(name, event, hooks)
	local run = event == "say" and D.say or D.trade
	local f = function(e)
		local q = D.quests[name]
		if q ~= nil then return run(q, e, hooks) end
	end
	D.ours[f] = name
	return f
end

-- the env's handlers to match the quest's current rules; a handler the script defines in Lua stays
local function sync(env, name, hooks)
	local q = D.quests[name]
	for _, ev in ipairs(EVENTS) do
		local event, key = ev[1], ev[2]
		local current = rawget(env, key)
		local owner = current ~= nil and D.ours[current] or nil
		local mine = owner == name
		if current ~= nil and not mine and (owner == nil or has_rules(q, event)) then
			-- a Lua handler, or another quest's (attach refuses both; a later change can make either): kept, logged once
			if has_rules(q, event) then
				local seen = logged_kept[env] or {}
				logged_kept[env] = seen
				local what = owner == nil and "lua" or owner
				if seen[event] ~= what then
					seen[event] = what
					if owner == nil then
						D.log(string.format("quest data %s: the script defines %s in Lua; the data's %s rules are not used there", name, event, event))
					else
						D.log(string.format("quest data %s: %s is quest data %s in this script; %s's %s rules are not used there", name, event, owner, name, event))
					end
				end
			end
		elseif has_rules(q, event) then
			if current == nil then rawset(env, key, make_handler(name, event, hooks)) end
		elseif mine then
			rawset(env, key, nil)
		end
	end
end

local function missing_hooks(q, hooks)
	local out = {}
	for _, h in ipairs(q.hooks or {}) do
		if type(hooks[h]) ~= "function" then out[#out + 1] = h end
	end
	return out
end

-- After a script has run (the zone: at the end of LuaParser::LoadScript; the runner: after the script's chunk): every
-- say or trade an attached quest has rules for must still be the engine's handler. A script that defines the handler
-- after quest.data (`function event_say(e)` further down) has replaced it, which is both data and Lua (3.8): true, or
-- nil and "say is quest data NAME; remove one". A handler the script removed is put back.
function D.check(env)
	local names = {}
	for name, set in pairs(D.attached) do
		if set[env] ~= nil then names[#names + 1] = name end
	end
	table.sort(names)
	for _, name in ipairs(names) do
		local q = D.quests[name]
		for _, ev in ipairs(EVENTS) do
			local event, key = ev[1], ev[2]
			local current = rawget(env, key)
			if current ~= nil and has_rules(q, event) then
				local owner = D.ours[current]
				if owner == nil then
					return nil, string.format("%s is quest data %s; remove one", event, name)
				elseif owner ~= name then
					return nil, string.format("%s is quest data %s and %s; remove one", event, owner, name)
				end
			end
		end
		sync(env, name, D.attached[name][env])
	end
	return true
end

-- Which quest data owns this handler (nil when the script wrote it): QuestRegister refuses to overwrite one.
function D.owner(f)
	return D.ours[f]
end

function D.attach(name, env, hooks)
	if type(name) ~= "string" or name == "" then error("quest.data: the name must be a string", 2) end
	if type(env) ~= "table" then error("quest.data: no script environment", 2) end
	if hooks ~= nil and type(hooks) ~= "table" then error("quest.data: hooks must be a table of functions", 2) end
	hooks = hooks or {}
	local q = D.quests[name]
	for _, ev in ipairs(EVENTS) do
		local event, key = ev[1], ev[2]
		local current = rawget(env, key)
		if current ~= nil and has_rules(q, event) then
			local owner = D.ours[current]
			if owner == nil or owner == name then
				error(string.format("%s is quest data %s; remove one", event, name), 0)
			end
			error(string.format("%s is quest data %s and %s; remove one", event, owner, name), 0)
		end
	end
	if q ~= nil then
		local missing = missing_hooks(q, hooks)
		if #missing > 0 then
			error(string.format("quest data %s names hook %s, which the script does not define", name, missing[1]), 0)
		end
	end
	local set = D.attached[name]
	if set == nil then
		set = setmetatable({}, { __mode = "k" })
		D.attached[name] = set
	end
	set[env] = hooks
	sync(env, name, hooks)
	return q ~= nil
end

-- {name = body | false}: load every body (text, an empty environment); keep nothing staged unless all load.
-- true, or nil and the reasons ("name: why", one per line).
function D.prepare(changes)
	D.staged = nil
	local staged, errors = {}, {}
	for name, body in pairs(changes) do
		if body == false then
			staged[name] = false
		else
			local chunk, err = load(body, "=quest_data:" .. name, "t", {})
			local ok, q = false, err
			if chunk then ok, q = pcall(chunk) end
			if not ok then
				errors[#errors + 1] = name .. ": " .. tostring(q)
			elseif type(q) ~= "table" or q.format ~= 1 or q.name ~= name or type(q.say) ~= "table" or type(q.trade) ~= "table" then
				errors[#errors + 1] = name .. ": not a compiled quest of format 1 named " .. name
			else
				staged[name] = q
			end
		end
	end
	if #errors > 0 then
		table.sort(errors)
		return nil, table.concat(errors, "\n")
	end
	D.staged = staged
	return true
end

-- swap the staged tables in; every env attached to a changed name gains or loses its handlers. Returns the number
-- of names changed.
function D.commit()
	local staged = D.staged
	D.staged = nil
	if staged == nil then return 0 end
	local n = 0
	for name, q in pairs(staged) do
		D.quests[name] = q or nil
		n = n + 1
	end
	for name in pairs(staged) do
		local q = D.quests[name]
		for env, hooks in pairs(D.attached[name] or {}) do
			sync(env, name, hooks)
			if q ~= nil then
				local missing = missing_hooks(q, hooks)
				if #missing > 0 then
					D.log(string.format("quest data %s names hook %s, which a script attached to it does not define", name, missing[1]))
				end
			end
		end
	end
	return n
end

function D.discard()
	D.staged = nil
end

-- {name = body}: a script load reading what is published (the zone, quest-data.md 4.3), outside a live change. The
-- bodies are prepared and committed at once, without touching a pending D.prepare: a name loaded here is taken out of
-- the staged set, since what was read now is at least as new. All or nothing, as D.prepare: true, or nil and why.
function D.load(changes)
	local saved = D.staged
	D.staged = nil
	local ok, err = D.prepare(changes)
	if ok then
		D.commit()
		if saved ~= nil then
			for name in pairs(changes) do saved[name] = nil end
		end
	end
	D.staged = saved
	return ok, err
end

return D
