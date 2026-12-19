-- s5_19 (slice S5-19 live test, docs/server/zone-state.md 8): load for the continuous copy of a zone to its backup.
-- Installed for one zone as <zone>/player.lua by s5_19_script.sql (s5_19_copy.sh fills in @TYPE@ and @PET_SPELL@);
-- removed again by s5_19_script_off.sql. One GM account: the load is quest NPCs, the GM's pet and the GM.
-- "s519 setup":   the GM and its pet cannot be hurt; the GM gets a pet (spell @PET_SPELL@) when it has none
-- "s519 load N":  N invulnerable NPCs of types @TYPE@ around the GM (entity variable s519): the even ones roam (a new
--                 point every 2 s, within 60 units of where they came up), the odd ones fight the GM; the pet fights
--                 the first odd one. "s519 load done <n>"
-- "s519 clear":   every s519 NPC goes, the roaming stops. "s519 clear done <n>"
-- "s519 phase X": "s519 PHASE X" (s5_19_copy.sh reads the lines between the phase markers)
local TYPES = { @TYPE@ }
local PET_SPELL = @PET_SPELL@

local function ours()
	local out = {}
	for npc in eq.get_entity_list():GetNPCList().entries do
		if npc:EntityVariableExists("s519") then
			out[#out + 1] = npc
		end
	end
	return out
end

local function invul(c)
	c:SetInvul(true)
	local p = c:GetPet()
	if p.valid then
		p:SetInvul(true)
	end
end

function event_timer(e)
	if e.timer ~= "s519roam" then
		return
	end
	for _, npc in ipairs(ours()) do
		if npc:GetEntityVariable("s519") == "roam" then
			local hx = tonumber(npc:GetEntityVariable("s519x")) or npc:GetX()
			local hy = tonumber(npc:GetEntityVariable("s519y")) or npc:GetY()
			local hz = tonumber(npc:GetEntityVariable("s519z")) or npc:GetZ()
			npc:MoveTo(hx + math.random(-60, 60), hy + math.random(-60, 60), hz, math.random(0, 511), false)
		end
	end
end

function event_say(e)
	local c = e.self
	local phase = string.match(e.message, "^s519 phase (%w+)$")
	local load = tonumber(string.match(e.message, "^s519 load (%d+)$") or "")
	if phase ~= nil then
		c:Message(15, "s519 PHASE " .. phase)
	elseif e.message == "s519 setup" then
		if not c:GetPet().valid then
			c:SpellFinished(PET_SPELL, c)
		end
		invul(c)
		c:Message(15, "s519 setup done: pet " .. (c:GetPet().valid and c:GetPet():GetCleanName() or "none"))
	elseif load ~= nil then
		local n, fighter = 0, nil
		for i = 1, load do
			local a = (i / load) * 2 * math.pi
			local x, y, z = c:GetX() + math.cos(a) * 40, c:GetY() + math.sin(a) * 40, c:GetZ()
			-- Rotate pairs so each type has both roaming and fighting NPCs.
			local type_id = TYPES[math.floor((i - 1) / 2) % #TYPES + 1]
			local m = eq.spawn2(type_id, 0, 0, x, y, z, c:GetHeading())
			if m ~= nil and m.valid then
				local q = m:CastToNPC()
				q:SetInvul(true)
				if i % 2 == 0 then
					q:SetEntityVariable("s519", "roam")
					q:SetEntityVariable("s519x", tostring(x))
					q:SetEntityVariable("s519y", tostring(y))
					q:SetEntityVariable("s519z", tostring(z))
				else
					q:SetEntityVariable("s519", "fight")
					q:AddToHateList(c, 100, 10)
					fighter = fighter or q
				end
				n = n + 1
			end
		end
		local p = c:GetPet()
		if fighter ~= nil and p.valid then
			fighter:AddToHateList(p, 500, 10)
			p:AddToHateList(fighter, 400, 10)
		end
		invul(c)
		eq.set_timer("s519roam", 2000)
		c:Message(15, string.format("s519 load done %d", n))
	elseif e.message == "s519 clear" then
		eq.stop_timer("s519roam")
		local n = 0
		for _, npc in ipairs(ours()) do
			npc:Depop(false)
			n = n + 1
		end
		c:Message(15, string.format("s519 clear done %d", n))
	end
end
