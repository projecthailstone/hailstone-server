-- zs_npc (slice S5-3 live test, docs/server/zone-state.md 16.2): NPC core state #zonestate saves.
-- Installed for one zone as <zone>/player.lua by zs_npc_script.sql (zs_npc.sh fills in @TYPE@ and @ITEM@); removed
-- again by zs_npc_script_off.sql.
-- "zs_npc setup" from a GM: an NPC of type @TYPE@ spawned by quest beside the GM, with item @ITEM@ in its loot, the
-- entity variable zs_npc = quest, special ability 35 on, ac overridden (ModifyNPCStat), and signal 77 (its script,
-- <zone>/@TYPE@.lua, then sets a proximity); and the nearest NPC of a spawn point given item @ITEM@ and zs_npc = spawn.
-- "zs_npc additem": the quest NPC gets item @ITEM@ again (#zonestate npc shows its generation go up).
local TYPE = @TYPE@
local ITEM = @ITEM@

local function quest_npc()
	for npc in eq.get_entity_list():GetNPCList().entries do
		if npc:EntityVariableExists("zs_npc") and npc:GetEntityVariable("zs_npc") == "quest" then
			return npc
		end
	end
	return nil
end

function event_say(e)
	local c = e.self
	if e.message == "zs_npc setup" then
		local m = eq.spawn2(TYPE, 0, 0, c:GetX() + 10, c:GetY(), c:GetZ(), c:GetHeading())
		if m == nil or not m.valid then
			c:Message(15, "zs_npc setup: cannot spawn NPC type " .. TYPE)
			return
		end
		local q = m:CastToNPC()
		q:SetEntityVariable("zs_npc", "quest")
		q:AddItem(ITEM, 1)
		q:SetSpecialAbility(35, 1)
		q:ModifyNPCStat("ac", "1234")
		q:Signal(77)

		local best, best_d
		for npc in eq.get_entity_list():GetNPCList().entries do
			if npc:GetSpawnPointID() ~= 0 and npc:GetID() ~= q:GetID() then
				local dx, dy = npc:GetX() - c:GetX(), npc:GetY() - c:GetY()
				local d = dx * dx + dy * dy
				if best == nil or d < best_d then
					best, best_d = npc, d
				end
			end
		end
		if best == nil then
			c:Message(15, "zs_npc setup: no spawn point NPC in this zone")
			return
		end
		best:SetEntityVariable("zs_npc", "spawn")
		best:AddItem(ITEM, 1)
		c:Message(15, string.format("zs_npc setup done: quest NPC %s, spawn NPC %s (spawn2 %d)", q:GetName(),
			best:GetName(), best:GetSpawnPointID()))
	elseif e.message == "zs_npc additem" then
		local q = quest_npc()
		if q == nil then
			c:Message(15, "zs_npc additem: no quest NPC")
			return
		end
		q:AddItem(ITEM, 2)
		c:Message(15, "zs_npc additem done: " .. q:GetName())
	end
end
