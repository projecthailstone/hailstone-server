-- conv/Regex.pl: converted from Perl by utils/quests/convert/pl2lua.py
local P = require("hs_perl")
local plugin = require("plugin")

quest.npc({zone = "conv", file = "Regex"}, P.handlers({
	-- a Perl regex keyword, and saylinks in the reply
	say = function(e)
		if P.m(e.message, [[hail]], "i") then
			quest.say("Greetings. Do you want to " .. eq.say_link("sharpen", false, "sharpen a blade") .. " or hear [stories]?")
		elseif P.m(e.message, [[^sharpen.*$]], "i") then
			quest.emote("sharpens a blade for " .. e.self:GetCleanName() .. ".")
			quest.summonitem(5013)
		end
	end,
	signal = function(e)
		quest.say("A signal.")
	end,
}))
