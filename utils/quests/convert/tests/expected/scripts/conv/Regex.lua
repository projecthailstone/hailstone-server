-- conv/Regex.pl: converted from Perl by utils/quests/convert/pl2lua.py
local P = require("hs_perl")
local plugin = require("plugin")

quest.data("conv/Regex")
quest.npc({zone = "conv", file = "Regex"}, P.handlers({
	-- a Perl regex keyword, and saylinks in the reply
	signal = function(e)
		quest.say("A signal.")
	end,
}))
