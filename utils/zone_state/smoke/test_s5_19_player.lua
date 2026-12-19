-- Run with Lua 5.2+ from the source root. No game server or game data needed.
local file = assert(io.open("utils/zone_state/smoke/s5_19_player.lua"))
local source = file:read("*a")
file:close()

local function noop() end
local function zero() return 0 end

local function check(ids, count, fail_at)
	local groups, calls, message = {}, 0, nil
	local gm = {
		SetInvul = noop, GetX = zero, GetY = zero, GetZ = zero, GetHeading = zero,
		GetPet = function() return {valid = false} end,
		Message = function(_, _, text) message = text end
	}
	local function spawn(id)
		calls = calls + 1
		if calls == fail_at then return nil end
		local group = groups[id] or {roam = 0, fight = 0}
		groups[id] = group
		local npc = {SetInvul = noop, AddToHateList = noop}
		function npc:SetEntityVariable(key, value)
			if key == "s519" then group[value] = group[value] + 1 end
		end
		return {valid = true, CastToNPC = function() return npc end}
	end

	local env = {eq = {set_timer = noop, spawn2 = spawn}}
	setmetatable(env, {__index = _G})
	local chunk = source:gsub("@TYPE@", table.concat(ids, ",")):gsub("@PET_SPELL@", "58")
	assert(load(chunk, "s519", "t", env))()
	env.event_say({self = gm, message = "s519 load " .. count})
	local expected = count - (fail_at and 1 or 0)
	assert(calls == count and message == "s519 load done " .. expected)
	local total = 0
	for _, id in ipairs(ids) do
		local group = groups[id] or {roam = 0, fight = 0}
		local n = group.roam + group.fight
		assert(math.abs(group.roam - group.fight) <= 1)
		assert(n <= 2 * math.ceil(count / (2 * #ids)))
		total = total + n
	end
	assert(total == expected)
end

for _, ids in ipairs({{4007}, {4007, 4009, 4010, 4017}}) do
	for _, count in ipairs({1, 40, 830, 875}) do
		check(ids, count)
	end
	check(ids, 40, 2)
end
print("10 load fixture cases passed")
