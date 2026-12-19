-- zs_ai (slice S5-4 live test, docs/server/zone-state.md 16.4): NPC combat and AI state #zonestate saves.
-- Installed for one zone as <zone>/player.lua by zs_ai_script.sql (zs_ai.sh fills in @TYPE@, @BUFF@ and @DEBUFF@);
-- removed again by zs_ai_script_off.sql.
-- "zs_ai invul": the GM cannot be hurt (not carried across zones: said again after the zone boots fresh).
-- "zs_ai setup": an NPC of type @TYPE@ spawned by quest beside the GM, with the entity variable zs_ai, engaged on the
--   GM (AddToHateList), the GM's max-hp buff @BUFF@ and snare @DEBUFF@ on it (cast by the GM: caster data), and the
--   NPC held in place (it should not chase the GM out of range).
-- "zs_ai cast": the NPC starts a 12 s cast of @DEBUFF@ at the GM (a cast in progress for the save).
local TYPE = @TYPE@
local BUFF = @BUFF@
local DEBUFF = @DEBUFF@

local function quest_npc()
	for npc in eq.get_entity_list():GetNPCList().entries do
		if npc:EntityVariableExists("zs_ai") then
			return npc
		end
	end
	return nil
end

function event_say(e)
	local c = e.self
	if e.message == "zs_ai invul" then
		c:SetInvul(true)
		c:Message(15, "zs_ai invul done")
	elseif e.message == "zs_ai setup" then
		c:SetInvul(true)
		local m = eq.spawn2(TYPE, 0, 0, c:GetX() + 5, c:GetY(), c:GetZ(), c:GetHeading())
		if m == nil or not m.valid then
			c:Message(15, "zs_ai setup: cannot spawn NPC type " .. TYPE)
			return
		end
		local q = m:CastToNPC()
		q:SetEntityVariable("zs_ai", "quest")
		local before = q:GetMaxHP()
		q:SetAllowBeneficial(true) -- a client's beneficial spell on an NPC is refused otherwise (IsBeneficialAllowed)
		c:SpellFinished(BUFF, q)
		q:SetAllowBeneficial(false)
		c:SpellFinished(DEBUFF, q)
		q:AddToHateList(c, 500, 10)
		c:Message(15, string.format("zs_ai setup done: %s engaged %s max hp %d -> %d buff %s debuff %s",
			q:GetName(), tostring(q:IsEngaged()), before, q:GetMaxHP(), tostring(q:FindBuff(BUFF)),
			tostring(q:FindBuff(DEBUFF))))
	elseif e.message == "zs_ai cast" then
		local q = quest_npc()
		if q == nil then
			c:Message(15, "zs_ai cast: no quest NPC")
			return
		end
		local ok = q:CastSpell(DEBUFF, c:GetID(), 10, 12000, 0)
		c:Message(15, string.format("zs_ai cast done: %s casting %s", q:GetName(), tostring(ok)))
	end
end
