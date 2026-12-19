-- Quest test runner, Lua side (docs/server/quest-tests.md): runs one event of a Lua quest against a mock server and
-- prints what the quest did, one JSON array per line, under the names runner.pl uses. Run by quest_runner_lua.
--
--   quest_runner_lua runner.lua CASE.json

---------------------------------------------------------------------------------------------------------------------
-- JSON, enough for the case files and the trace
local json = {}

local function skip(s, i)
	return s:find("[^ \t\r\n]", i) or #s + 1
end

local decode_value
local escapes = { ['"'] = '"', ["\\"] = "\\", ["/"] = "/", b = "\b", f = "\f", n = "\n", r = "\r", t = "\t" }

local function decode_string(s, i)
	local out, j = {}, i + 1
	while true do
		local c = s:sub(j, j)
		if c == '"' then
			return table.concat(out), j + 1
		elseif c == "\\" then
			local e = s:sub(j + 1, j + 1)
			if e == "u" then
				local code = tonumber(s:sub(j + 2, j + 5), 16)
				out[#out + 1] = utf8.char(code)
				j = j + 6
			else
				out[#out + 1] = escapes[e] or e
				j = j + 2
			end
		elseif c == "" then
			error("unterminated string")
		else
			out[#out + 1] = c
			j = j + 1
		end
	end
end

decode_value = function(s, i)
	i = skip(s, i)
	local c = s:sub(i, i)
	if c == "{" then
		local t = {}
		i = skip(s, i + 1)
		if s:sub(i, i) == "}" then return t, i + 1 end
		while true do
			local k
			k, i = decode_string(s, skip(s, i))
			i = skip(s, i)
			assert(s:sub(i, i) == ":", "expected ':'")
			t[k], i = decode_value(s, i + 1)
			i = skip(s, i)
			local d = s:sub(i, i)
			if d == "}" then return t, i + 1 end
			assert(d == ",", "expected ','")
			i = i + 1
		end
	elseif c == "[" then
		local t = {}
		i = skip(s, i + 1)
		if s:sub(i, i) == "]" then return t, i + 1 end
		while true do
			t[#t + 1], i = decode_value(s, i)
			i = skip(s, i)
			local d = s:sub(i, i)
			if d == "]" then return t, i + 1 end
			assert(d == ",", "expected ','")
			i = i + 1
		end
	elseif c == '"' then
		return decode_string(s, i)
	elseif s:sub(i, i + 3) == "true" then
		return true, i + 4
	elseif s:sub(i, i + 4) == "false" then
		return false, i + 5
	elseif s:sub(i, i + 3) == "null" then
		return nil, i + 4
	else
		local num = s:match("^-?%d+%.?%d*[eE]?[-+]?%d*", i)
		assert(num and #num > 0, "bad JSON at " .. i)
		return tonumber(num), i + #num
	end
end

function json.decode(s)
	return (decode_value(s, 1))
end

local function is_array(t)
	local n = 0
	for k in pairs(t) do
		if type(k) ~= "number" then return false end
		n = n + 1
	end
	return n == #t
end

function json.encode(v)
	local t = type(v)
	if t == "nil" then
		return "null"
	elseif t == "boolean" then
		return tostring(v)
	elseif t == "number" then
		if v == math.floor(v) and v > -1e15 and v < 1e15 then
			return string.format("%d", v)
		end
		return string.format("%.14g", v)
	elseif t == "string" then
		-- every byte above 0x7f as \u00XX (quests are Latin-1 text), as runner.pl writes them
		return '"' .. v:gsub('[%c"\\\128-\255]', function(c)
			local m = { ['"'] = '\\"', ["\\"] = "\\\\", ["\n"] = "\\n", ["\r"] = "\\r", ["\t"] = "\\t" }
			return m[c] or string.format("\\u%04x", c:byte())
		end) .. '"'
	elseif t == "table" then
		if is_array(v) then
			local parts = {}
			for i = 1, #v do parts[i] = json.encode(v[i]) end
			return "[" .. table.concat(parts, ",") .. "]"
		end
		local keys = {}
		for k in pairs(v) do keys[#keys + 1] = tostring(k) end
		table.sort(keys)
		local parts = {}
		for _, k in ipairs(keys) do
			local val = v[k]
			if val == nil then val = v[tonumber(k)] end
			parts[#parts + 1] = json.encode(k) .. ":" .. json.encode(val)
		end
		return "{" .. table.concat(parts, ",") .. "}"
	end
	return '"<' .. t .. '>"'
end

local function slurp(path)
	local f = assert(io.open(path, "rb"))
	local s = f:read("a")
	f:close()
	return s
end

---------------------------------------------------------------------------------------------------------------------
local case = json.decode(slurp(arg[1]))
local rules = json.decode(slurp(case.rules))
local STATE = rules.state
for kind, values in pairs(case.state or {}) do
	STATE[kind] = STATE[kind] or {}
	for k, v in pairs(values) do STATE[kind][k] = v end
end
-- values a case takes away ({"client": ["faction_level"]}: no faction), since JSON null cannot be merged in
for kind, keys in pairs(case.unset or {}) do
	for _, k in ipairs(keys) do
		if STATE[kind] then STATE[kind][k] = nil end
	end
end

local TRACE = {}
local function record(...)
	TRACE[#TRACE + 1] = table.pack(...)
end

local function is_query(name, prefixes, names)
	for _, p in ipairs(prefixes) do
		if name:sub(1, #p) == p then return true end
	end
	for _, n in ipairs(names) do
		if name == n then return true end
	end
	return false
end

local mock_kind = setmetatable({}, { __mode = "k" })

local function plain(v)
	if type(v) == "table" then
		if mock_kind[v] then return "<" .. mock_kind[v] .. ">" end
		local out = {}
		for k, x in pairs(v) do out[k] = plain(x) end
		return out
	end
	if type(v) == "number" and math.type(v) == "float" and v == math.floor(v) then
		return math.tointeger(v)
	end
	return v
end

local function record_call(name, ...)
	local args = table.pack(...)
	local entry = { name, n = 1 }
	for i = 1, args.n do
		entry[i + 1] = plain(args[i])
	end
	entry.n = args.n + 1
	TRACE[#TRACE + 1] = entry
end

---------------------------------------------------------------------------------------------------------------------
-- hand-ins, as NPC::CheckHandin (and runner.pl): money must match exactly; one item bucket for the event
local HANDIN = nil

local function check_handin(required_items, required_money)
	local h = HANDIN
	if not h then return false end
	for _, c in ipairs({ "platinum", "gold", "silver", "copper" }) do
		if (h.money[c] or 0) ~= (required_money[c] or 0) then return false end
	end
	if #h.items == 0 or #required_items == 0 then
		if #h.items > 0 or #required_items > 0 then return false end
		h.money = {}
		return true
	end
	local before = {}
	for i, it in ipairs(h.items) do before[i] = { it[1], it[2] } end
	for _, r in ipairs(required_items) do
		local need = r[2]
		for _, it in ipairs(h.items) do
			if need <= 0 then break end
			if it[1] == r[1] and it[2] > 0 then
				local use = math.min(need, it[2])
				it[2] = it[2] - use
				need = need - use
			end
		end
		if need > 0 then
			h.items = before
			return false
		end
	end
	local left = {}
	for _, it in ipairs(h.items) do
		if it[2] > 0 then left[#left + 1] = it end
	end
	h.items = left
	h.money = {}
	return true
end

local function finish_handin()
	if not HANDIN then return end
	for _, it in ipairs(HANDIN.items) do
		if it[2] > 0 then record("return", it[1], it[2]) end
	end
	local m = HANDIN.money
	if (m.platinum or 0) > 0 or (m.gold or 0) > 0 or (m.silver or 0) > 0 or (m.copper or 0) > 0 then
		record("return_money", m.copper or 0, m.silver or 0, m.gold or 0, m.platinum or 0)
	end
end

---------------------------------------------------------------------------------------------------------------------
-- mock classes and objects: methods the quests' extension modules add (Client, NPC, Mob, ...) run for real; queries
-- answer from the state; anything else is recorded as "kind:Method"
local classes = {
	client = { "Client", "Mob", "Entity" },
	npc = { "NPC", "Mob", "Entity" },
	mob = { "Mob", "Entity" },
	bot = { "Bot", "Mob", "Entity" },
	corpse = { "Corpse", "Mob", "Entity" },
	group = { "Group" },
	raid = { "Raid" },
	door = { "Door" },
	object = { "Object" },
	spawn = { "Spawn" },
	inventory = { "Inventory" },
	spell = { "Spell" },
	expedition = { "Expedition" },
	list = {},
	entity_list = { "EntityList" },
	item = { "ItemInst" },
	zone = { "Zone" },
}
for _, list in pairs(classes) do
	for _, name in ipairs(list) do
		_G[name] = _G[name] or {}
	end
end

local function answer(kind, data, name)
	if data[name] ~= nil then return data[name] end
	local a = (rules.answers[kind] or {})[name]
	if a ~= nil then
		if type(a) == "string" and a:sub(1, 1) == "$" then
			return (STATE[kind] or {})[a:sub(2)]
		end
		return a
	end
	if name:sub(1, 2) == "Is" or name:sub(1, 3) == "Has" or name:sub(1, 3) == "Can" then
		return false
	end
	return 0
end

local make_object

local object_meta = {}
object_meta.__index = function(self, name)
	local kind = mock_kind[self]
	if name == "valid" then return not rawget(self, "__invalid") end
	if name == "null" then return rawget(self, "__invalid") and true or false end
	if name == "entries" and kind == "list" then return function() return nil end end
	for _, class_name in ipairs(classes[kind] or {}) do
		local f = rawget(_G[class_name], name)
		if f ~= nil then return f end
	end
	-- a case that sets client.buckets answers GetBucket(key) from it (quest data's bucket condition)
	if name == "GetBucket" and kind == "client" and STATE.client.buckets ~= nil then
		return function(_, key) return STATE.client.buckets[key] or "" end
	end
	if name == "CheckHandin" then
		return function(_, other, handin, required, items)
			local req_items, req_money = {}, {}
			for k, v in pairs(required or {}) do
				local id = tonumber(k)
				if id then
					if id ~= 0 then req_items[#req_items + 1] = { id, v } end
				else
					req_money[k] = v
				end
			end
			table.sort(req_items, function(a, b) return a[1] < b[1] end)
			return check_handin(req_items, req_money)
		end
	end
	local data = rawget(self, "__data") or {}
	local object_kind = rules.object_queries[name]
	local exact_query = false
	for _, q in ipairs(rules.query_methods) do
		if q == name then exact_query = true break end
	end
	if object_kind == nil and not exact_query then -- GetClientVersion is a number, not a client
		for p, k in pairs(rules.object_query_prefixes) do
			if name:sub(1, #p) == p then object_kind = k break end
		end
	end
	if object_kind then
		return function(me) return object_kind == "self" and me or make_object(object_kind) end
	end
	if is_query(name, rules.query_method_prefixes, rules.query_methods) then
		return function(_, ...) return answer(kind, data, name) end
	end
	return function(_, ...)
		record_call(kind .. ":" .. name, ...)
		return 1 -- as runner.pl: a recorded call answers 1
	end
end
object_meta.__eq = function(a, b) return rawequal(a, b) end

make_object = function(kind, data, invalid)
	local o = setmetatable({ __data = data or {}, __invalid = invalid }, object_meta)
	mock_kind[o] = kind
	return o
end

local client = make_object("client")
local npc = make_object("npc")
local entity_list = make_object("entity_list")

local function function_answer(name)
	local a = rules.function_answers[name]
	if a ~= nil then
		if type(a) == "string" and a:sub(1, 1) == "$" then
			local kind, key = a:match("^%$(%w+)%.(.+)$")
			return (STATE[kind] or {})[key]
		end
		return a
	end
	return nil
end

local function mock_namespace(prefix, overrides)
	return setmetatable(overrides, {
		__index = function(_, name)
			local object_kind = rules.function_object_answers[name]
			if object_kind then
				return function() return make_object(object_kind) end
			end
			if is_query(name, rules.query_function_prefixes, rules.query_functions) then
				return function(...)
					local a = function_answer(name)
					if a ~= nil then return a end
					if name:sub(1, 2) == "is" or name:sub(1, 3) == "has" then return false end
					return 0
				end
			end
			return function(...) record_call(prefix .. name, ...) return 1 end -- as runner.pl: a recorded call answers 1
		end,
	})
end

local function link(text, link_name)
	return "[" .. ((link_name ~= nil and link_name ~= "") and link_name or text) .. "]"
end

quest = mock_namespace("quest.", {
	ChooseRandom = function(first) return first end,
	saylink = function(text, silent, link_name) return link(text, link_name) end,
	silent_saylink = function(text, link_name) return link(text, link_name) end,
	varlink = function(id) return "[item " .. tostring(id) .. "]" end,
	handin = function(h)
		local items, money = {}, {}
		for k, v in pairs(h) do
			local id = tonumber(k)
			if id and id ~= 0 then
				items[#items + 1] = { id, tonumber(v) or 0 }
			elseif not id then
				money[k] = tonumber(v) or 0
			end
		end
		table.sort(items, function(a, b) return a[1] < b[1] end)
		return check_handin(items, money)
	end,
})

eq = mock_namespace("eq.", {
	ChooseRandom = function(first) return first end,
	say_link = function(text, silent, link_name) return link(text, link_name) end,
	get_entity_list = function() return entity_list end,
	get_initiator = function() return client end,
	get_owner = function() return npc end,
	get_qglobals = function() return STATE.client.globals or {} end,
	seconds = function(s)
		local n, unit = tostring(s):match("^(%d+)(%a?)$")
		local m = { s = 1, m = 60, h = 3600, d = 86400 }
		return (tonumber(n) or 0) * (m[unit] or 1)
	end,
	debug = function() end,
	get_zone_time = function() return { zone_hour = STATE.zone.hour, zone_minute = STATE.zone.minute, zone_time = STATE.zone.hour * 100 + STATE.zone.minute } end,
})

-- deterministic, as rand() in runner.pl
math.random = function(m, n)
	if m == nil then return 0 end
	if n == nil then return 1 end
	return m
end
math.randomseed = function() end
os.time = function() return 1700000000 end

---------------------------------------------------------------------------------------------------------------------
local root = case.root
local here_dir = arg[0]:match("^(.*)/[^/]*$") or "."
-- hs_perl and hs_quest_data are the zone's: zone/lua in the source tree, lua/ beside this file where the build ships
-- the runner (tools/quest-runner, docs/server/management.md slice 5); the rest is the quests'
package.path = here_dir .. "/lua/?.lua;" .. here_dir .. "/../../../zone/lua/?.lua;" .. root .. "/lua_modules/?.lua;" .. root .. "/lua_modules/?/init.lua;" .. package.path

local function run_file(path, env)
	local code = slurp(path)
	if code:sub(1, 3) == "\239\187\191" then code = code:sub(4) end
	if code:sub(1, 1) == "#" then code = "--" .. code:sub(2) end
	local chunk, err = load(code, "@" .. path, "t", env)
	if not chunk then return nil, err end
	return pcall(chunk)
end

local function out(entry)
	local parts = {}
	for i = 1, entry.n or #entry do parts[i] = json.encode(entry[i]) end
	io.write("[" .. table.concat(parts, ",") .. "]\n")
end

do
	-- the zone's constant tables (Class, Skill, MT, ...), generated from zone/lua_general.cpp
	local here = arg[0]:match("^(.*)/[^/]*$") or "."
	local constants = loadfile(here .. "/constants.lua", "t", _G)
	if constants then constants() end
	-- classes quests construct: Spell(id)
	setmetatable(Spell, { __call = function(_, id) return make_object("spell", { GetID = id, ID = id }) end })
	local init = root .. "/global/script_init.lua"
	local f = io.open(init, "rb")
	if f then
		f:close()
		local ok, err = run_file(init, _G)
		if not ok then
			out({ "error", "init", tostring(err), n = 3 })
		end
	end
end
TRACE = {}

-- the event table, as zone/lua_parser_events.cpp builds it
local e = { self = npc, other = client }
local event = case.event
local vars = case.vars or {}
if event == "say" then
	e.message = vars.text or ""
	e.language = vars.language or 0
elseif event == "item" then
	local trade = { self = npc, other = client }
	local items = {}
	for n = 1, 8 do
		local it = (case.items or {})[n]
		if it then
			trade["item" .. n] = make_object("item", { GetID = it[1], GetCharges = it[2] or 1, GetItemID = it[1] })
			items[#items + 1] = { it[1], it[2] or 1 }
		else
			trade["item" .. n] = make_object("item", { GetID = 0 }, true)
		end
	end
	local money = case.money or {}
	for _, c in ipairs({ "platinum", "gold", "silver", "copper" }) do
		trade[c] = money[c] or 0
		e[c] = money[c] or 0
	end
	e.trade = trade
	HANDIN = { items = items, money = { platinum = trade.platinum, gold = trade.gold, silver = trade.silver, copper = trade.copper } }
elseif event == "signal" then
	e.signal = vars.signal or 0
elseif event == "timer" then
	e.timer = vars.timer or ""
elseif event == "waypoint_arrive" or event == "waypoint_depart" then
	e.wp = vars.wp or 0
elseif event == "combat" then
	e.joined = vars.combat_state == nil and true or (vars.combat_state == 1)
elseif event == "hp" then
	e.hp_event = vars.hpevent or -1
	e.inc_hp_event = vars.inchpevent or -1
end
for _, field in ipairs({ "door", "item", "owner", "target", "corpse", "object", "spell" }) do
	if e[field] == nil then e[field] = make_object(field == "owner" and "client" or (field == "target" and "mob" or field)) end
end
for k, v in pairs(case.lua_vars or {}) do e[k] = v end

local env = setmetatable({}, { __index = _G })
-- quest data (docs/server/quest-data.md sections 3.8 and 8): the zone's engine, run on the compiled form of
-- ROOT/quest_data/<name>.json, compiled by the compiler world publishes with
local QD = require("hs_quest_data")

-- the package the zone would load this script in (zone/lua_parser.cpp): quest.data is for NPC scripts only
local function script_package(script)
	local base = script:match("([^/]+)%.lua$") or ""
	if base:match("^player") or base == "global_player" then return "player" end
	for _, k in ipairs({ "global_npc", "global_zone", "global_bot", "global_merc", "zone", "bot", "merc", "script_init" }) do
		if base == k then return k end
	end
	local dir = script:match("([^/]+)/[^/]+$")
	if dir == "items" then return "item" elseif dir == "spells" then return "spell" elseif dir == "encounters" then return "encounter" end
	return "npc"
end

-- the quest format: quest.npc(target, {say = ...}) makes the handlers the script's event_ functions
for _, kind in ipairs({ "npc", "global_npc", "player", "global_player", "item", "spell", "encounter", "zone",
	"global_zone", "bot", "global_bot", "merc", "global_merc" }) do
	rawset(quest, kind, function(target, handlers)
		SCRIPT_KIND = kind
		for name, f in pairs(handlers) do
			local owner = QD.owner(rawget(env, "event_" .. name))
			if owner then error(string.format("%s is quest data %s; remove one", name, owner), 2) end
			env["event_" .. name] = f
		end
	end)
end

rawset(quest, "data", function(name, hooks)
	local package_kind = script_package(case.script)
	if package_kind ~= "npc" then
		error("quest.data is for NPC scripts; " .. package_kind .. " cannot use it", 2)
	end
	if type(name) ~= "string" then error("quest.data: the name must be a string", 2) end
	local path = root .. "/quest_data/" .. name .. ".json"
	local f = io.open(path, "rb")
	if not f then
		-- the zone logs this and attaches nothing; a test fails instead, so a fixture cannot pass by saying nothing
		error("quest data " .. name .. " is not published (no " .. path .. ")", 2)
	end
	local text = f:read("a")
	f:close()
	local body, errors = hs_quest_compile(text)
	if not body then error("quest data " .. name .. ": " .. errors, 2) end
	local ok, err = QD.prepare({ [name] = body })
	if not ok then error(err, 2) end
	QD.commit()
	QD.attach(name, env, hooks)
end)
local base = case.script:match("([^/]+)%.lua$") or ""
if base:match("^player") or base == "global_player" then SCRIPT_KIND = "player" end
local ok, err = run_file(case.script, env)
if ok then
	-- a say or trade the script defined after quest.data replaced the data's: a load error, as in the zone (3.8)
	ok, err = QD.check(env)
end
if not ok then
	out({ "error", "load", tostring(err), n = 3 })
	return -- the host, like the zone, has no os.exit (zone-hosts.md 3.7)
end

-- the zone spawns an NPC before anything else happens to it: run its spawn handler first, unrecorded
if event ~= "spawn" and type(rawget(env, "event_spawn")) == "function" then
	pcall(env.event_spawn, { self = npc, other = client })
	TRACE = {}
end

-- a player script's events are the client's: e.self is the client
if SCRIPT_KIND == "player" or SCRIPT_KIND == "global_player" then
	e.self, e.other = client, npc
end

local handler_name = "event_" .. (event == "item" and "trade" or event)
local handler = rawget(env, handler_name)
if type(handler) == "function" then
	local done, run_err = pcall(handler, e)
	if not done then
		local msg = tostring(run_err):gsub("^[^:]*:%d+: ", "")
		record("error", "run", msg)
	end
else
	record("no_handler", "EVENT_" .. (event == "item" and "ITEM" or event:upper()))
end
finish_handin()

for _, entry in ipairs(TRACE) do out(entry) end
