-- hs_perl: what quests converted from Perl need to keep Perl's meaning in Lua (docs/server/quests.md). The
-- converter (utils/quests/convert/pl2lua.py) writes calls to these; built into the zone (zone/lua/hs_perl.lua) so a
-- content change cannot break converted quests.
local P = {}

-- the event being handled: set first thing by every converted handler, read by helper functions and the plugins
P.E = nil
-- captures of the last successful regex match: Perl's $1, $2, ...
P.c = {}

-- per-event tables: %itemcount and %qglobals are one table for the whole event, as in Perl, so a hand-in check
-- that takes items out of it is seen by the return of the rest
local event_tables = {}

-- kind is the script's kind ("npc" when nil): it says which of e.self and e.other is the client
function P.begin(e, kind)
	P.E = e
	P.kind = kind or "npc"
	event_tables = {}
	P.c = {}
	return e
end

-- a converted script's handlers: each sets the event up (P.begin) and puts the one it interrupted back after, since
-- an event can run inside another (a spawn inside a hand-in runs the new NPC's spawn handler at once)
function P.handlers(kind, handlers)
	if handlers == nil then kind, handlers = "npc", kind end
	local out = {}
	for name, f in pairs(handlers) do
		out[name] = function(e, ...)
			local saved_e, saved_kind, saved_tables, saved_c = P.E, P.kind, event_tables, P.c
			P.begin(e, kind)
			local result = table.pack(pcall(f, e, ...))
			P.E, P.kind, event_tables, P.c = saved_e, saved_kind, saved_tables, saved_c
			if not result[1] then error(result[2], 0) end
			return table.unpack(result, 2, result.n)
		end
	end
	return out
end

-- Perl truth: undef, 0, "0" and "" are false; an object handle is false when it points at nothing
function P.t(v)
	if v == nil or v == false or v == 0 or v == "" or v == "0" then
		return false
	end
	if type(v) == "userdata" or type(v) == "table" then
		local ok, valid = pcall(function() return v.valid end)
		if ok and valid == false then return false end
		local ok2, null = pcall(function() return v.null end)
		if ok2 and null == true then return false end
	end
	return true
end

-- as a string: undef is ""
function P.s(v)
	if v == nil or v == false then return "" end
	if v == true then return "1" end
	return tostring(v)
end

-- as a number: undef and text that does not start with a number are 0, "12abc" is 12
function P.n(v)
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

-- a hash key: Perl's keys are strings, so 5, 5.0 and "5" are one key
function P.k(v)
	if type(v) == "number" then
		if v == math.floor(v) and v > -1e15 and v < 1e15 then return string.format("%d", v) end
		return tostring(v)
	end
	return P.s(v)
end

function P.int(v)
	local n = P.n(v)
	if n >= 0 then return math.floor(n) end
	return math.ceil(n)
end

function P.rand(n)
	if n == nil or P.n(n) == 0 then n = 1 end
	return math.random() * P.n(n)
end

function P.eq(a, b) return P.s(a) == P.s(b) end
function P.ne(a, b) return P.s(a) ~= P.s(b) end
function P.cmp(a, b)
	a, b = P.s(a), P.s(b)
	if a < b then return -1 elseif a > b then return 1 end
	return 0
end
function P.ncmp(a, b)
	a, b = P.n(a), P.n(b)
	if a < b then return -1 elseif a > b then return 1 end
	return 0
end

-- || and && return a value in Perl, and 0 and "" are false
function P.or_(a, b)
	if P.t(a) then return a end
	return b
end
function P.and_(a, b)
	if not P.t(a) then return a end
	return b
end
function P.if_(cond, a, b)
	if cond then return a end
	return b
end

-- regexes (perlre, zone/lua_regex.cpp)
function P.m(s, rx, flags)
	local m = perlre.match(P.s(s), rx, flags or "")
	if m then
		P.c = m
		return true
	end
	return false
end

-- a match in list context: its captures ($1, $2, ...), or with /g every match; an empty list when it fails
function P.mlist(s, rx, flags)
	flags = flags or ""
	if flags:find("g", 1, true) then
		local out = perlre.matchall(P.s(s), rx, flags)
		for i = 1, #out do
			if out[i] == false then out[i] = nil end
		end
		return out
	end
	local m = perlre.match(P.s(s), rx, flags)
	if not m then return {} end
	P.c = m
	if #m == 0 and m[0] ~= nil and m[1] == nil then return {1} end -- no groups: (1)
	local out = {}
	for i = 1, #m do out[i] = m[i] end
	return out
end

function P.subst(s, rx, repl, flags)
	local out, n = perlre.subst(P.s(s), rx, repl, flags or "")
	return out, n
end

-- a value put into a substitution's replacement: '$' is literal
function P.rx_lit(v)
	return (P.s(v):gsub("%$", "$$")) -- "$$" is a literal $ in the replacement
end

-- tr/abc/xyz/: returns the new string and the count
function P.tr(s, from, to)
	s = P.s(s)
	local function expand(set)
		local out = {}
		local i = 1
		while i <= #set do
			local c = set:sub(i, i)
			if set:sub(i + 1, i + 1) == "-" and i + 2 <= #set then
				for b = c:byte(), set:byte(i + 2) do out[#out + 1] = string.char(b) end
				i = i + 3
			else
				out[#out + 1] = c
				i = i + 1
			end
		end
		return out
	end
	local f, t = expand(from), expand(to)
	local map, count = {}, 0
	for i, c in ipairs(f) do map[c] = t[i] or t[#t] or c end
	local out = s:gsub(".", function(c)
		if map[c] then
			count = count + 1
			return map[c]
		end
	end)
	return out, count
end

function P.split(rx, s, limit)
	return perlre.split(rx, P.s(s), limit or 0)
end

function P.join(sep, list)
	local parts = {}
	for i = 1, #list do parts[i] = P.s(list[i]) end
	return table.concat(parts, P.s(sep))
end

-- the keys of a hash, as strings in a fixed order
function P.keys(h)
	local out = {}
	for k in pairs(h or {}) do out[#out + 1] = P.k(k) end
	table.sort(out)
	return out
end

function P.values(h)
	local out = {}
	for _, k in ipairs(P.keys(h)) do
		local v = h[k]
		if v == nil then v = h[tonumber(k)] end
		out[#out + 1] = v
	end
	return out
end

function P.list(...)
	local out = {}
	for i = 1, select("#", ...) do
		local v = select(i, ...)
		out[#out + 1] = v
	end
	return out
end

function P.push(t, ...)
	for i = 1, select("#", ...) do t[#t + 1] = (select(i, ...)) end
	return #t
end

function P.unshift(t, ...)
	local n = select("#", ...)
	for i = n, 1, -1 do table.insert(t, 1, (select(i, ...))) end
	return #t
end

function P.shift(t)
	if t == nil or #t == 0 then return nil end
	return table.remove(t, 1)
end

function P.pop(t)
	if t == nil or #t == 0 then return nil end
	return table.remove(t)
end

-- Perl string functions (offsets from 0, -1 for not found)
function P.length(s) return #P.s(s) end
function P.lc(s) return P.s(s):lower() end
function P.uc(s) return P.s(s):upper() end
function P.lcfirst(s) s = P.s(s) return s:sub(1, 1):lower() .. s:sub(2) end
function P.ucfirst(s) s = P.s(s) return s:sub(1, 1):upper() .. s:sub(2) end

function P.substr(s, offset, len)
	s = P.s(s)
	offset = P.int(offset)
	if offset < 0 then offset = #s + offset end
	if offset < 0 then offset = 0 end
	local last
	if len == nil then
		last = #s
	else
		len = P.int(len)
		last = len < 0 and (#s + len) or (offset + len)
	end
	return s:sub(offset + 1, last)
end

function P.index(s, sub, pos)
	s, sub = P.s(s), P.s(sub)
	local start = pos and math.max(P.int(pos), 0) + 1 or 1
	local i = s:find(sub, start, true)
	return i and (i - 1) or -1
end

function P.rindex(s, sub)
	s, sub = P.s(s), P.s(sub)
	local last = -1
	local i = s:find(sub, 1, true)
	while i do
		last = i - 1
		i = s:find(sub, i + 1, true)
	end
	return last
end

function P.sprintf(fmt, ...)
	local args = table.pack(...)
	local i = 0
	local out = P.s(fmt):gsub("%%([-+ #0]*%d*%.?%d*)([%a%%])", function(flags, conv)
		if conv == "%" then return "%" end
		i = i + 1
		local v = args[i]
		if conv == "s" then
			return string.format("%" .. flags .. "s", P.s(v))
		elseif conv == "d" or conv == "i" or conv == "u" then
			return string.format("%" .. flags .. "d", P.int(v))
		elseif conv == "x" or conv == "X" or conv == "o" or conv == "c" then
			return string.format("%" .. flags .. conv, P.int(v))
		else
			return string.format("%" .. flags .. conv, P.n(v))
		end
	end)
	return out
end

function P.rep(s, n)
	return string.rep(P.s(s), math.max(P.int(n), 0))
end

-- the event's hand-in, as Perl's %itemcount, $item1.., $item1_charges..: item ids as keys, and "0" counting the
-- empty trade slots
function P.itemcount(e)
	e = e or P.E
	if event_tables.itemcount and event_tables.itemcount_e == e then return event_tables.itemcount end
	local out = {}
	event_tables.itemcount, event_tables.itemcount_e = out, e
	local empty = 0
	local trade = e and e.trade
	for n = 1, 8 do
		local it = trade and trade["item" .. n]
		if it ~= nil and P.t(it) then
			local id = P.k(it:GetID())
			out[id] = (out[id] or 0) + 1
		else
			empty = empty + 1
		end
	end
	out["0"] = empty
	return out
end

function P.item(e, n)
	local it = e and e.trade and e.trade["item" .. n]
	if it ~= nil and P.t(it) then return it:GetID() end
	return 0
end

function P.item_charges(e, n)
	local it = e and e.trade and e.trade["item" .. n]
	if it ~= nil and P.t(it) then return it:GetCharges() end
	return 0
end

function P.item_inst(e, n)
	local it = e and e.trade and e.trade["item" .. n]
	if it ~= nil and P.t(it) then return it end
	return nil
end

function P.money(e, kind)
	return (e and e.trade and e.trade[kind]) or 0
end

-- Perl's %qglobals for the event
function P.qglobals(e, kind)
	e = e or P.E
	if event_tables.qglobals then return event_tables.qglobals end
	local q
	if kind == "player" then
		q = eq.get_qglobals(e.self)
	elseif e.self ~= nil and e.other ~= nil then
		q = eq.get_qglobals(e.self, e.other)
	else
		q = eq.get_qglobals()
	end
	event_tables.qglobals = q or {}
	return event_tables.qglobals
end

-- localtime in list context: {sec, min, hour, mday, mon, year, wday, yday, isdst}
function P.localtime(t)
	local d = os.date("*t", t and P.int(t) or os.time())
	return {d.sec, d.min, d.hour, d.day, d.month - 1, d.year - 1900, d.wday - 1, d.yday - 1, d.isdst and 1 or 0}
end

function P.scalar_localtime(t)
	return os.date("%a %b %e %H:%M:%S %Y", t or os.time())
end

-- the client and the NPC of the event being handled (plugins do not know the script's kind)
function P.client(e)
	e = e or P.E
	if e == nil then return nil end
	local kind = P.kind
	if kind == "player" or kind == "global_player" then return e.self end
	if kind == "item" then return e.owner end
	if kind == "spell" then return e.target end
	return e.other
end

function P.npc(e)
	e = e or P.E
	if e == nil then return nil end
	local kind = P.kind
	if kind == "player" or kind == "global_player" or kind == "item" or kind == "spell" then return e.other end
	return e.self
end

-- plugin::val('name'): one of the variables Perl exported to the event's script
local val_getters = {
	client = function(e) return P.client(e) end,
	npc = function(e) return P.npc(e) end,
	mob = function(e) return P.npc(e) end,
	entity_list = function() return eq.get_entity_list() end,
	name = function(e) local c = P.client(e) return c and c:GetName() end,
	race = function(e) local c = P.client(e) return c and c:GetRaceName() end,
	class = function(e) local c = P.client(e) return c and c:GetClassName() end,
	ulevel = function(e) local c = P.client(e) return c and c:GetLevel() end,
	userid = function(e) local c = P.client(e) return c and c:GetID() end,
	status = function(e) local c = P.client(e) return c and c:Admin() end,
	uguild_id = function(e) local c = P.client(e) return c and c:GuildID() end,
	uguildrank = function(e) local c = P.client(e) return c and c:GuildRank() end,
	charid = function(e) local c = P.client(e) return c and c:CharacterID() end,
	mname = function(e) local n = P.npc(e) return n and n:GetName() end,
	mobid = function(e) local n = P.npc(e) return n and n:GetID() end,
	mlevel = function(e) local n = P.npc(e) return n and n:GetLevel() end,
	x = function(e) local n = P.npc(e) return n and n:GetX() end,
	y = function(e) local n = P.npc(e) return n and n:GetY() end,
	z = function(e) local n = P.npc(e) return n and n:GetZ() end,
	h = function(e) local n = P.npc(e) return n and n:GetHeading() end,
	faction = function() return quest.faction_level() end,
	zonesn = function() return eq.get_zone_short_name() end,
	zoneln = function() return eq.get_zone_long_name() end,
	zoneid = function() return eq.get_zone_id() end,
	instanceid = function() return eq.get_zone_instance_id() end,
	instanceversion = function() return eq.get_zone_instance_version() end,
	text = function(e) return e.message end,
	signal = function(e) return e.signal end,
	timer = function(e) return e.timer end,
	wp = function(e) return e.wp end,
	copper = function(e) return P.money(e, "copper") end,
	silver = function(e) return P.money(e, "silver") end,
	gold = function(e) return P.money(e, "gold") end,
	platinum = function(e) return P.money(e, "platinum") end,
	itemcount = function(e) return P.itemcount(e) end,
	qglobals = function(e) return P.qglobals(e, (P.kind == "player" or P.kind == "global_player") and "player" or nil) end,
}

function P.val(name)
	name = P.s(name):gsub("^[%$%%@]", "")
	local e = P.E
	local get = val_getters[name]
	if get then return get(e) end
	local n, what = name:match("^item(%d)(.*)$")
	if n then
		n = tonumber(n)
		if what == "" then return P.item(e, n) end
		if what == "_charges" then return P.item_charges(e, n) end
		if what == "_inst" then return P.item_inst(e, n) end
		if what == "_attuned" then return 0 end
	end
	return nil
end

-- what a Perl method returning a list gives in Lua, as a list: an entity list object (GetNPCList(), GetHateList(),
-- ...: its entries), or a table of values
function P.entries(v)
	local out = {}
	if v == nil then return out end
	local ok, it = pcall(function() return v.entries end)
	if ok and type(it) == "function" then
		for x in it do out[#out + 1] = x end
		return out
	end
	if ok and type(it) == "table" then v = it end
	if type(v) == "table" then
		for i = 1, #v do out[i] = v[i] end
		if #out == 0 then
			-- a table keyed from 0 or by name
			for _, k in ipairs(P.keys(v)) do out[#out + 1] = v[k] or v[tonumber(k)] end
		end
	end
	return out
end

-- %h = @list: pairs into a hash
function P.list_hash(t)
	local out = {}
	for i = 1, #t - 1, 2 do out[P.k(t[i])] = t[i + 1] end
	return out
end

-- %h = f(): a sub converted from Perl returns a hash as its table; a list of pairs also makes one
function P.as_hash(...)
	local n = select("#", ...)
	local first = ...
	if n == 1 and type(first) == "table" then
		if #first == 0 or next(first, #first) ~= nil then return P.copy(first) end
		return P.list_hash(first)
	end
	return P.list_hash({...})
end

-- lists
function P.range(a, b)
	local out = {}
	for i = P.int(a), P.int(b) do out[#out + 1] = i end
	return out
end

function P.concat_lists(...)
	local out = {}
	for i = 1, select("#", ...) do
		local t = select(i, ...)
		if t ~= nil then
			for j = 1, #t do out[#out + 1] = t[j] end
		end
	end
	return out
end

-- a hash flattened into a list (key, value, ...), keys in a fixed order
function P.hash_list(h)
	local out = {}
	for _, k in ipairs(P.keys(h)) do
		local v = h[k]
		if v == nil then v = h[tonumber(k)] end
		out[#out + 1] = k
		out[#out + 1] = v
	end
	return out
end

function P.copy(t)
	local out = {}
	for k, v in pairs(t or {}) do out[k] = v end
	return out
end

-- splice(@a, offset, length, list): removes and returns the elements, puts the list in their place
function P.splice(t, offset, len, ...)
	local n = #t
	offset = offset and P.int(offset) or 0
	if offset < 0 then offset = n + offset end
	if offset > n then offset = n end
	if len == nil then len = n - offset else len = P.int(len) end
	if len < 0 then len = math.max(n - offset + len, 0) end
	local removed = {}
	for i = 1, len do
		if offset + 1 > #t then break end
		removed[#removed + 1] = table.remove(t, offset + 1)
	end
	local add = table.pack(...)
	for i = add.n, 1, -1 do table.insert(t, offset + 1, add[i]) end
	return removed
end

function P.reverse(t)
	local out = {}
	for i = #t, 1, -1 do out[#out + 1] = t[i] end
	return out
end

-- sort: by string by default; cmp returns true when a sorts first. Stable, like Perl's mergesort.
function P.sort(t, before)
	local idx = {}
	for i = 1, #t do idx[i] = i end
	before = before or function(a, b) return P.s(a) < P.s(b) end
	table.sort(idx, function(i, j)
		local a, b = t[i], t[j]
		if before(a, b) then return true end
		if before(b, a) then return false end
		return i < j
	end)
	local out = {}
	for i = 1, #idx do out[i] = t[idx[i]] end
	return out
end

function P.grep(t, f)
	local out = {}
	for i = 1, #t do
		if f(t[i]) then out[#out + 1] = t[i] end
	end
	return out
end

function P.map(t, f)
	local out = {}
	for i = 1, #t do
		local r = table.pack(f(t[i]))
		for j = 1, r.n do out[#out + 1] = r[j] end
	end
	return out
end

-- numbers
function P.mod(a, b)
	a, b = P.int(a), P.int(b)
	if b == 0 then error("Illegal modulus zero") end
	return a - b * math.floor(a / b)
end

function P.defined_or(a, b)
	if a ~= nil then return a end
	return b
end

function P.ord(s)
	s = P.s(s)
	if s == "" then return 0 end
	return s:byte(1)
end

function P.hex(s)
	return tonumber((P.s(s):gsub("^0[xX]", "")), 16) or 0
end

function P.oct(s)
	s = P.s(s)
	if s:match("^0[xX]") then return P.hex(s) end
	if s:match("^0[bB]") then return tonumber(s:sub(3), 2) or 0 end
	return tonumber(s, 8) or 0
end

function P.atan2(y, x)
	return math.atan(P.n(y), P.n(x))
end

-- strings
function P.quotemeta(s)
	return (P.s(s):gsub("([^%w_])", "\\%1"))
end

function P.chomp(s)
	if s == nil then return nil end
	return (P.s(s):gsub("\n$", ""))
end

function P.chop(s)
	if s == nil then return nil end
	s = P.s(s)
	return s:sub(1, -2)
end

-- ref(): what a value refers to
function P.ref(v)
	local t = type(v)
	if t == "table" then
		if #v > 0 or next(v) == nil then return "ARRAY" end
		return "HASH"
	end
	if t == "function" then return "CODE" end
	if t == "userdata" then return "OBJECT" end
	return ""
end

return P
