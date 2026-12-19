-- conv/Check_Handin.pl: converted from Perl by utils/quests/convert/pl2lua.py
local P = require("hs_perl")
local plugin = require("plugin")

quest.npc({zone = "conv", file = "Check_Handin"}, P.handlers({
	trade = function(e)
		-- plugin.check_handin hand-ins; the unused items are the server's (plugin.return_items does nothing)
		if P.t(plugin.check_handin(P.itemcount(e), 20001, 2, 20002, 1)) then
			quest.say("All three.")
			quest.summonitem(quest.ChooseRandom(20010, 20011, 20012))
			quest.faction(262, 5)
			quest.exp(1000)
		elseif P.t(plugin.check_handin(P.itemcount(e), 20003, 1)) or P.t(plugin.check_handin(P.itemcount(e), 20004, 1)) then
			quest.say("Either one will do.")
			quest.givecash(math.random(9), 0, math.random(3), 0)
		end
		plugin.return_items(P.itemcount(e))
	end,
}))
