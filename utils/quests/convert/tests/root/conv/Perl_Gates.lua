-- conv/Perl_Gates.pl: converted from Perl by utils/quests/convert/pl2lua.py
local P = require("hs_perl")
local plugin = require("plugin")

quest.npc({zone = "conv", file = "Perl_Gates"}, P.handlers({
	say = function(e)
		-- a gate around a group of keywords: its conditions are copied onto each rule; P.n(text) == N becomes ge and le
		if P.n(quest.faction_level()) <= 5 then
			if e.message:findi("hail") ~= nil then
				quest.say("Welcome, " .. e.other:GetName() .. ".")
			end
			if e.message:findi("quest") ~= nil and P.n(P.qglobals(e)["conv_step"]) >= 2 then
				quest.say("Go on, then.")
				quest.targlobal("conv_step", "3", "D1", e.self:GetNPCTypeID(), e.other:CharacterID(), eq.get_zone_id())
			end
			if e.message:findi("ward") ~= nil and P.n(e.other:GetBucket("conv_ward")) == 3 then
				quest.say("The ward holds.")
			end
		end
	end,
	trade = function(e)
		-- conditions before and after a hand-in
		if P.n(quest.faction_level()) <= 3 and P.t(plugin.check_handin(P.itemcount(e), 20020, 1)) then
			quest.say("For a friend.")
			quest.summonitem(20021)
		elseif P.t(plugin.check_handin(P.itemcount(e), 20022, 1)) and e.other:GetLevel() >= 30 then
			quest.say("You are ready.")
			quest.summonitem(20023)
		end
		plugin.return_items(P.itemcount(e))
	end,
}))
