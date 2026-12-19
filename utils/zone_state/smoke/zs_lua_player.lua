-- zs_lua (slice S5-8 live test, docs/server/zone-state.md 16.7): a quest script's file-level state survives a
-- #zonestate save and load. Installed for one zone as <zone>/player.lua by zs_lua_script.sql (zs_lua.sh fills in
-- @TYPE@); removed again by zs_lua_script_off.sql.
-- File-level state of every kind the capture carries: a counter, a list and an index that share their entries, a
-- table that holds itself, a quest NPC object, a module class instance (lua_modules/aa_box), a global.
-- "zs_lua setup": spawns a quest NPC of type @TYPE@ beside the GM (entity variable zs_lua = quest), keeps it in
--   npc_ref, and signals it 9: its script (<zone>/@TYPE@.lua) then holds a closure made at runtime, which the
--   capture refuses (that script is reset at a load).
-- "zs_lua bump": one more of everything (counter, an entry in the list and the index, a point in the box, the global).
-- "zs_lua status": the state as one line.
-- "zs_lua npc": signals the quest NPC 10: its script says its own state.
local TYPE = @TYPE@

local counter = 0
local list = {}
local index = {}
local ring = { name = "ring" }
ring.self = ring
local npc_ref = nil
local has_box, box = pcall(require, "aa_box")
local area = has_box and box() or nil

local function bump(c)
	counter = counter + 1
	local key = "k" .. counter
	local entry = { key = key, n = counter }
	table.insert(list, entry)
	index[key] = entry
	if area then
		area:add(c:GetX() + counter, c:GetY() - counter)
	end
	zs_lua_global = "g" .. counter
end

local function status()
	local shared = #list > 0
	for _, e in ipairs(list) do
		if index[e.key] ~= e then
			shared = false
		end
	end
	local npc = "nil"
	if npc_ref ~= nil and npc_ref.valid then
		npc = (npc_ref:GetCleanName():gsub(" ", "_")) .. ":" .. npc_ref:GetEntityVariable("zs_lua")
	end
	local a = "none"
	if area then
		a = string.format("%d/%d", math.floor(area.left - area.right), math.floor(area.top - area.bottom))
	end
	return string.format("zs_lua status: counter %d list %d shared %s ring %s npc %s area %s global %s", counter, #list,
		tostring(shared), tostring(ring.self == ring and ring.name == "ring"), npc, a, tostring(zs_lua_global))
end

function event_say(e)
	local c = e.self
	if e.message == "zs_lua setup" then
		local m = eq.spawn2(TYPE, 0, 0, c:GetX() + 10, c:GetY(), c:GetZ(), c:GetHeading())
		if m == nil or not m.valid then
			c:Message(15, "zs_lua setup: cannot spawn NPC type " .. TYPE)
			return
		end
		npc_ref = m:CastToNPC()
		npc_ref:SetEntityVariable("zs_lua", "quest")
		eq.signal(TYPE, 9)
		c:Message(15, "zs_lua setup done: box " .. tostring(has_box))
	elseif e.message == "zs_lua bump" then
		bump(c)
		c:Message(15, "zs_lua bumped " .. counter)
	elseif e.message == "zs_lua status" then
		c:Message(15, status())
	elseif e.message == "zs_lua npc" then
		eq.signal(TYPE, 10)
	end
end
