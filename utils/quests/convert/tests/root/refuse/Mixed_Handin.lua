-- conditions mixed between hand-ins
local P = require("hs_perl")
local plugin = require("plugin")
quest.npc({zone = "refuse", file = "Mixed_Handin"}, P.handlers({
	trade = function(e)
		if P.t(plugin.check_handin(P.itemcount(e), 20041, 1)) and e.other:GetLevel() >= 10 and P.t(plugin.check_handin(P.itemcount(e), 20042, 1)) then
			quest.say("Both.")
		end
	end,
}))
