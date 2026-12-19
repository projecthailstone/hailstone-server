-- zs_pets (slice S5-5 live test, docs/server/zone-state.md 16.7): a pet, a bot and a merc in a fight #zonestate
-- saves. Installed for one zone as <zone>/player.lua by zs_pets_script.sql (zs_pets.sh fills in @TYPE@, @PET_SPELL@ and
-- @BOT_SPELL@); removed again by zs_pets_script_off.sql.
-- "zs_pets invul": the GM, the GM's pet, bots and merc cannot be hurt (not carried across zones: said again after the
--   zone boots fresh).
-- "zs_pets setup": an NPC of type @TYPE@ spawned by quest beside the GM, with the entity variable zs_pets, invulnerable
--   and held in place; the GM's pet (spell @PET_SPELL@, when the GM has none), the GM's bots and merc set on it, and it
--   on them and on the GM.
-- "zs_pets timer set": the first bot's recast timer of spell @BOT_SPELL@ set to 10 minutes.
-- "zs_pets timer": that timer's remaining ms, per bot ("zs_pets timer <bot> <ms>").
-- "zs_pets swarm": the first bot casts @SWARM_SPELL@ (a swarm pet spell; 0: none) on a fresh quest NPC of type @TYPE@
--   (made invulnerable after the cast), and the bot's swarm pets are counted ("zs_pets swarm done: <n> of <bot>").
-- "zs_pets camp": the GM's bots camp (Bot::Camp: ^botcamp refuses while the GM is engaged) ("zs_pets camp done: <n>").
local TYPE = @TYPE@
local PET_SPELL = @PET_SPELL@
local BOT_SPELL = @BOT_SPELL@
local SWARM_SPELL = @SWARM_SPELL@

local function quest_npc()
	for npc in eq.get_entity_list():GetNPCList().entries do
		if npc:EntityVariableExists("zs_pets") then
			return npc
		end
	end
	return nil
end

local function bots(c)
	local out = {}
	for b in eq.get_entity_list():GetBotListByCharacterID(c:CharacterID()).entries do
		out[#out + 1] = b
	end
	return out
end

local function merc(c)
	for m in eq.get_entity_list():GetMobList().entries do
		if m:IsMerc() and m:GetOwner().valid and m:GetOwner():GetID() == c:GetID() then
			return m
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
	for _, b in ipairs(bots(c)) do
		b:SetInvul(true)
	end
	local m = merc(c)
	if m ~= nil then
		m:SetInvul(true)
	end
end

local function fight(q, m)
	m:AddToHateList(q, 500, 10)
	q:AddToHateList(m, 400, 10)
end

function event_say(e)
	local c = e.self
	if e.message == "zs_pets invul" then
		invul(c)
		c:Message(15, "zs_pets invul done")
	elseif e.message == "zs_pets setup" then
		local m = eq.spawn2(TYPE, 0, 0, c:GetX() + 5, c:GetY(), c:GetZ(), c:GetHeading())
		if m == nil or not m.valid then
			c:Message(15, "zs_pets setup: cannot spawn NPC type " .. TYPE)
			return
		end
		local q = m:CastToNPC()
		q:SetEntityVariable("zs_pets", "quest")
		q:SetInvul(true)
		if not c:GetPet().valid then
			c:SpellFinished(PET_SPELL, c)
		end
		invul(c)
		local p = c:GetPet()
		q:AddToHateList(c, 100, 10)
		if p.valid then
			fight(q, p)
		end
		local names = {}
		for _, b in ipairs(bots(c)) do
			fight(q, b)
			names[#names + 1] = b:GetCleanName()
		end
		local me = merc(c)
		if me ~= nil then
			fight(q, me)
		end
		c:SetTarget(q)
		c:Message(15, string.format("zs_pets setup done: npc %s pet %s bots %s merc %s", q:GetCleanName(),
			p.valid and p:GetCleanName() or "none", table.concat(names, ","), me ~= nil and me:GetCleanName() or "none"))
	elseif e.message == "zs_pets timer set" then
		local list = bots(c)
		if #list == 0 then
			c:Message(15, "zs_pets timer: no bot")
			return
		end
		list[1]:SetSpellRecastTimer(BOT_SPELL, 600000)
		c:Message(15, string.format("zs_pets timer %s %d", list[1]:GetCleanName(), list[1]:GetSpellRecastTimer(BOT_SPELL)))
	elseif e.message == "zs_pets camp" then
		local list = bots(c)
		for _, b in ipairs(list) do
			b:Camp(true)
		end
		c:Message(15, string.format("zs_pets camp done: %d", #list))
	elseif e.message == "zs_pets swarm" then
		local list = bots(c)
		if #list == 0 or SWARM_SPELL == 0 then
			c:Message(15, "zs_pets swarm: no bot or no swarm spell")
			return
		end
		local b = list[1]
		local m = eq.spawn2(TYPE, 0, 0, c:GetX() - 5, c:GetY(), c:GetZ(), c:GetHeading())
		if m == nil or not m.valid then
			c:Message(15, "zs_pets swarm: cannot spawn NPC type " .. TYPE)
			return
		end
		local q = m:CastToNPC()
		q:SetEntityVariable("zs_pets_swarm", "target")
		b:SpellFinished(SWARM_SPELL, q, 22, 0, 4294967295, -1000) -- the Item slot (the default), unresistable
		q:SetInvul(true)
		local n = 0
		for npc in eq.get_entity_list():GetNPCList().entries do
			if npc:GetSwarmOwner() == b:GetID() then
				n = n + 1
			end
		end
		if n == 0 then
			c:Message(15, string.format("zs_pets swarm: %s made no swarm pet with spell %d", b:GetCleanName(),
				SWARM_SPELL))
			return
		end
		c:Message(15, string.format("zs_pets swarm done: %d of %s", n, b:GetCleanName()))
	elseif e.message == "zs_pets timer" then
		local list = bots(c)
		if #list == 0 then
			c:Message(15, "zs_pets timer: no bot")
		end
		for _, b in ipairs(list) do
			c:Message(15, string.format("zs_pets timer %s %d", b:GetCleanName(), b:GetSpellRecastTimer(BOT_SPELL)))
		end
	end
end
