-- zs_effects_death (slice S5-12 live test, docs/server/zone-state.md 10.1 and 16.12): NPC deaths after a copy, made
-- dead again by "#zonestate load <file> effects". Installed for one zone as <zone>/player.lua by
-- zs_effects_death_script.sql (zs_effects_death.sh fills in @TYPE@ and @ITEM@); removed by
-- zs_effects_death_script_off.sql.
-- "zs_death setup": the GM cannot be hurt; NPC A (type @TYPE@, item @ITEM@, 4p 3g 2s 1c) is spawned by quest beside
--   the GM; NPC B is the lowest-level spawn2 NPC of the zone (its spawn2 id kept in the data bucket zs_effects_death_b).
-- "zs_death kill" (after the save): A is moved 15 units away and killed by the GM; B is killed by the GM; NPC C (type
--   @TYPE@, item @ITEM@, 1p) is spawned (not in the copy) and killed by the GM. Each leaves a corpse with the GM as
--   its looter.
-- "zs_death alive": the quest-spawned NPCs of type @TYPE@ alive, and whether B's spawn2 has an NPC.
local TYPE = @TYPE@
local ITEM = @ITEM@

local function kill(c, m)
	m:Damage(c, m:GetHP() + 1000000, 0, 0, false)
end

local function quest_spawned()
	local out = {}
	for n in eq.get_entity_list():GetNPCList().entries do
		if n:GetNPCTypeID() == TYPE and n:GetSpawnPointID() == 0 then
			table.insert(out, n)
		end
	end
	return out
end

function event_say(e)
	local c = e.self
	if e.message == "zs_death setup" then
		c:SetInvul(true)
		for _, n in ipairs(quest_spawned()) do
			n:Depop(false)
		end
		local m = eq.spawn2(TYPE, 0, 0, c:GetX() + 5, c:GetY(), c:GetZ(), c:GetHeading())
		if m == nil or not m.valid then
			c:Message(15, "zs_death setup: cannot spawn NPC type " .. TYPE)
			return
		end
		local a = m:CastToNPC()
		a:AddItem(ITEM, 1)
		a:AddCash(1, 2, 3, 4)
		local b = nil
		for n in eq.get_entity_list():GetNPCList().entries do
			if n:GetSpawnPointID() > 0 and n:GetOwnerID() == 0 and (b == nil or n:GetLevel() < b:GetLevel()) then
				b = n
			end
		end
		if b == nil then
			c:Message(15, "zs_death setup: no spawn2 NPC in the zone")
			return
		end
		eq.set_data("zs_effects_death_b", tostring(b:GetSpawnPointID()))
		c:Message(15, string.format("zs_death setup done: a %s b %s spawn2 %d char %d", a:GetName(), b:GetName(),
			b:GetSpawnPointID(), c:CharacterID()))
	elseif e.message == "zs_death kill" then
		local list = quest_spawned()
		if #list ~= 1 then
			c:Message(15, string.format("zs_death kill: %d quest NPC(s) of type %d (want 1)", #list, TYPE))
			return
		end
		local a = list[1]
		a:GMMove(a:GetX() + 15, a:GetY(), a:GetZ(), a:GetHeading())
		kill(c, a)
		local spawn = tonumber(eq.get_data("zs_effects_death_b")) or 0
		local b = nil
		for n in eq.get_entity_list():GetNPCList().entries do
			if spawn > 0 and n:GetSpawnPointID() == spawn then
				b = n
			end
		end
		if b == nil then
			c:Message(15, "zs_death kill: NPC B of spawn2 " .. spawn .. " is not up")
			return
		end
		kill(c, b)
		local m = eq.spawn2(TYPE, 0, 0, c:GetX() - 5, c:GetY(), c:GetZ(), c:GetHeading())
		if m == nil or not m.valid then
			c:Message(15, "zs_death kill: cannot spawn NPC C")
			return
		end
		local q = m:CastToNPC()
		q:AddItem(ITEM, 1)
		q:AddCash(0, 0, 0, 1)
		kill(c, q)
		c:Message(15, string.format("zs_death kill done: quest NPCs left %d", #quest_spawned()))
	elseif e.message == "zs_death alive" then
		local spawn = tonumber(eq.get_data("zs_effects_death_b")) or 0
		local b = 0
		for n in eq.get_entity_list():GetNPCList().entries do
			if spawn > 0 and n:GetSpawnPointID() == spawn then
				b = b + 1
			end
		end
		c:Message(15, string.format("zs_death alive: quest %d spawn2 %d npcs %d", #quest_spawned(), spawn, b))
	end
end
