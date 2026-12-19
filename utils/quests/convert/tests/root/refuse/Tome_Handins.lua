-- plugin.try_tome_handins runs after every trade: kept as Lua (owner's answer 29)
local P = require("hs_perl")
local plugin = require("plugin")
quest.npc({zone = "refuse", file = "Tome_Handins"}, P.handlers({
	say = function(e)
		if e.message:findi("hail") ~= nil then
			quest.say("I train monks.")
		end
	end,
	trade = function(e)
		if P.t(plugin.check_handin(P.itemcount(e), 20030, 1)) then
			quest.say("Thanks.")
		end
		plugin.try_tome_handins(P.itemcount(e), e.other:GetClassName(), "Monk")
		plugin.return_items(P.itemcount(e))
	end,
}))
