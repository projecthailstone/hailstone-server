-- zs_lua (slice S5-8 live test): the quest NPC's script, installed as <zone>/<type>.lua by zs_lua_script.sql. Only the
-- NPC zs_lua_player.lua spawned (entity variable zs_lua = quest) answers. Signal 9 counts a hit and keeps a closure
-- made at runtime in a file-level local: the capture refuses that value, so this script's state is not carried and a
-- load resets it (zone-state.md 3.9). Signal 10 tells every client in the zone the script's state.
local hits = 0
local cb = nil

function event_signal(e)
	if not e.self:EntityVariableExists("zs_lua") or e.self:GetEntityVariable("zs_lua") ~= "quest" then
		return
	end
	if e.signal == 9 then
		hits = hits + 1
		cb = function() return hits end
	elseif e.signal == 10 then
		for c in eq.get_entity_list():GetClientList().entries do
			c:Message(15, string.format("zs_lua npc hits %d cb %s", hits, tostring(cb ~= nil)))
		end
	end
end
