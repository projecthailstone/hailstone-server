-- crescent/Blacktalon_Teel-qa.lua: GetClassName answers "Shadow Knight", so the Lua's "Shadowknight" never matches,
-- while the data's class 5 does. The converter takes the spelling; qtest.py diff finds the difference (its class
-- cases set the name the zone answers) and lua2data.py --write puts the script back
local P = require("hs_perl")
local plugin = require("plugin")
quest.npc({zone = "refuse", file = "Class_Spelling"}, P.handlers({
	trade = function(e)
		if e.other:GetClassName() == "Shadowknight" and P.t(plugin.check_handin(P.itemcount(e), 58648, 1)) then
			quest.faction(1129, 100)
			quest.summonitem(58752)
		end
		plugin.return_items(P.itemcount(e))
	end,
}))
