-- hand-ins joined by and stay Lua: NPC::CheckHandin uses up the first one's items when a later one fails, which a
-- rule (all or nothing) cannot do. Either order: here the later hand-in has the lower id, so diff's "one item short"
-- case alone could not tell
local P = require("hs_perl")
local plugin = require("plugin")
quest.npc({zone = "refuse", file = "And_Handins"}, P.handlers({
	trade = function(e)
		if P.t(plugin.check_handin(P.itemcount(e), 20051, 1)) and P.t(plugin.check_handin(P.itemcount(e), 20050, 1)) then
			quest.say("Both of them.")
		end
		plugin.return_items(P.itemcount(e))
	end,
}))
