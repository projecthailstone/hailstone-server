-- zs_npc (slice S5-3 live test): installed as <zone>/@TYPE@.lua by zs_npc_script.sql. Signal 77 (from
-- zs_npc_player.lua) makes this NPC set a quest proximity around itself (EntityList::proximity_list), which
-- #zonestate carries in section traps, kind 5.
function event_signal(e)
	if e.signal ~= 77 then
		return
	end
	local x, y, z = e.self:GetX(), e.self:GetY(), e.self:GetZ()
	eq.set_proximity(x - 20, x + 20, y - 20, y + 20, z - 10, z + 10)
end
