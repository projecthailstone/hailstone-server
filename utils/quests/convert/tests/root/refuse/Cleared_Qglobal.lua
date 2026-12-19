-- the event's qglobals copy cleared after delglobal, then tested by a later rule: the Lua sees it unset, the engine's
-- qglobals (read once per event) still hold it
local P = require("hs_perl")
local plugin = require("plugin")
quest.npc({zone = "refuse", file = "Cleared_Qglobal"}, P.handlers({
	trade = function(e)
		local qglobals = P.qglobals(e)
		if P.t(plugin.check_handin(P.itemcount(e), 20060, 1)) then
			quest.delglobal("refuse_stage")
			qglobals["refuse_stage"] = nil
			quest.say("Forgotten.")
		end
		if qglobals["refuse_stage"] == nil and P.t(plugin.check_handin(P.itemcount(e), 20061, 1)) then
			quest.say("A fresh start.")
		end
		plugin.return_items(P.itemcount(e))
	end,
}))
