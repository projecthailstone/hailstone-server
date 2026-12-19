-- zs_corpse (slice S5-6 live test, docs/server/zone-state.md 16.7): corpses, auras and beacons #zonestate saves.
-- Installed for one zone as <zone>/player.lua by zs_corpse_script.sql (zs_corpse.sh fills in @TYPE@, @ITEM@, @AURA@
-- and @RAIN@); removed again by zs_corpse_script_off.sql.
-- "zs_corpse invul": the GM cannot be hurt (not carried across zones: said again after the zone boots fresh).
-- "zs_corpse setup": an NPC of type @TYPE@ spawned by quest beside the GM with item @ITEM@ and 4p 3g 2s 1c, killed by
--   the GM (a client kill leaves a corpse); the corpse gets the entity variable zs_corpse=a, the GM as a looter and is
--   locked.
-- "zs_corpse aura": the GM casts aura spell @AURA@ on itself (an aura NPC in its aura list).
-- "zs_corpse rain": the GM casts @RAIN@, an AE with a duration centred on itself (a beacon).
local TYPE = @TYPE@
local ITEM = @ITEM@
local AURA = @AURA@
local RAIN = @RAIN@

function event_say(e)
	local c = e.self
	if e.message == "zs_corpse invul" then
		c:SetInvul(true)
		c:Message(15, "zs_corpse invul done")
	elseif e.message == "zs_corpse setup" then
		c:SetInvul(true)
		local m = eq.spawn2(TYPE, 0, 0, c:GetX() + 5, c:GetY(), c:GetZ(), c:GetHeading())
		if m == nil or not m.valid then
			c:Message(15, "zs_corpse setup: cannot spawn NPC type " .. TYPE)
			return
		end
		local q = m:CastToNPC()
		q:AddItem(ITEM, 1)
		q:AddCash(1, 2, 3, 4)
		local before = {}
		for corpse in eq.get_entity_list():GetCorpseList().entries do
			before[corpse:GetID()] = true
		end
		q:Damage(c, q:GetHP() + 1000000, 0, 0, false)
		local found = nil
		for corpse in eq.get_entity_list():GetCorpseList().entries do
			if not before[corpse:GetID()] and corpse:GetNPCTypeID() == TYPE then
				found = corpse
			end
		end
		if found == nil then
			c:Message(15, "zs_corpse setup: no corpse left by NPC type " .. TYPE)
			return
		end
		found:SetEntityVariable("zs_corpse", "a")
		found:AddLooter(c)
		found:Lock()
		c:Message(15, string.format("zs_corpse setup done: %s id %d items %d coin %dp%dg%ds%dc decay %d",
			found:GetName(), found:GetID(), found:CountItems(), found:GetPlatinum(), found:GetGold(), found:GetSilver(),
			found:GetCopper(), found:GetDecayTime()))
	elseif e.message == "zs_corpse aura" then
		-- a spell does not land on an invulnerable target, the caster itself included: off for the cast
		c:SetInvul(false)
		local ok = c:SpellFinished(AURA, c)
		c:SetInvul(true)
		c:Message(15, string.format("zs_corpse aura done: %s", tostring(ok)))
	elseif e.message == "zs_corpse rain" then
		local ok = c:SpellFinished(RAIN, c)
		c:Message(15, string.format("zs_corpse rain done: %s", tostring(ok)))
	end
end
