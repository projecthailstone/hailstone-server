-- conv/Say_Run.pl: converted from Perl by utils/quests/convert/pl2lua.py
local P = require("hs_perl")
local plugin = require("plugin")

quest.npc({zone = "conv", file = "Say_Run"}, P.handlers({
	-- a run of separate ifs: every match answers (rules that do not stop)
	say = function(e)
		if e.message:findi("Hail") ~= nil then
			quest.say("Ah, welcome. I sell [cloth] and [silk].")
		end
		if e.message:findi("cloth") ~= nil then
			quest.say("Cloth is cheap.")
			quest.summonitem(13045, 1)
		end
		if e.message:findi("silk") ~= nil then
			quest.say("Silk is dear.")
			quest.givecash(0, 5, 0, 0)
		end
	end,
}))
