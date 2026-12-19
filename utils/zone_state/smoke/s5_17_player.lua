-- s5_17 (slice S5-17 live test, docs/server/zone-state.md 7): a planned move between zone hosts with the GM in a
-- fight. Installed for one zone as <zone>/player.lua by s5_17_script.sql (s5_17_move.sh fills in @TYPE@ and
-- @PET_SPELL@); removed again by s5_17_script_off.sql.
-- "s517 setup":   an invulnerable NPC of type @TYPE@ beside the GM (entity variable s517), the GM's pet (spell
--                 @PET_SPELL@ when the GM has none), the NPC on the GM and the pet and the pet on the NPC
-- "s517 invul":   the GM and its pet cannot be hurt (said again after each move: not carried by a zone-in)
-- "s517 check":   "s517 CHECK engaged <0|1> hate_gm <n> hate_pet <n> pet <0|1> loc <x> <y> <z>"
-- "s517 phase X": "s517 PHASE X" (s5_17_move.sh waits for it to run the next step)
-- A player who gets signal 5170 (the move's injected cross-zone signal) sees "s517 signal 5170 seen by <name>".
local TYPE = @TYPE@
local PET_SPELL = @PET_SPELL@

local function quest_npc()
	for npc in eq.get_entity_list():GetNPCList().entries do
		if npc:EntityVariableExists("s517") then
			return npc
		end
	end
	return nil
end

local function invul(c)
	c:SetInvul(true)
	local p = c:GetPet()
	if p.valid then
		p:SetInvul(true)
	end
end

function event_say(e)
	local c = e.self
	local phase = string.match(e.message, "^s517 phase (%a+)$")
	if phase ~= nil then
		c:Message(15, "s517 PHASE " .. phase)
	elseif e.message == "s517 invul" then
		invul(c)
		c:Message(15, "s517 invul done")
	elseif e.message == "s517 setup" then
		local m = eq.spawn2(TYPE, 0, 0, c:GetX() + 5, c:GetY(), c:GetZ(), c:GetHeading())
		if m == nil or not m.valid then
			c:Message(15, "s517 setup: cannot spawn NPC type " .. TYPE)
			return
		end
		local q = m:CastToNPC()
		q:SetEntityVariable("s517", "quest")
		q:SetInvul(true)
		if not c:GetPet().valid then
			c:SpellFinished(PET_SPELL, c)
		end
		invul(c)
		local p = c:GetPet()
		q:AddToHateList(c, 100, 10)
		if p.valid then
			q:AddToHateList(p, 500, 10)
			p:AddToHateList(q, 400, 10)
		end
		c:SetTarget(q)
		c:Message(15, string.format("s517 setup done: npc %s pet %s", q:GetCleanName(),
			p.valid and p:GetCleanName() or "none"))
	elseif e.message == "s517 check" then
		local q = quest_npc()
		if q == nil then
			c:Message(15, "s517 CHECK no npc")
			return
		end
		local p = c:GetPet()
		c:SetTarget(q)
		c:Message(15, string.format("s517 CHECK engaged %d hate_gm %d hate_pet %d pet %d loc %d %d %d",
			q:IsEngaged() and 1 or 0, q:GetHateAmount(c), p.valid and q:GetHateAmount(p) or 0, p.valid and 1 or 0,
			math.floor(c:GetX() + 0.5), math.floor(c:GetY() + 0.5), math.floor(c:GetZ() + 0.5)))
	end
end

function event_signal(e)
	if e.signal == 5170 then
		e.self:Message(15, "s517 signal 5170 seen by " .. e.self:GetCleanName())
	end
end
