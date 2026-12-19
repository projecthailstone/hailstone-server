-- say and trade are quest data test/Data_Gates (quest_data/test/Data_Gates.json); hooks and the other events are Lua
local P = require("hs_perl")
quest.data("test/Data_Gates", P.handlers({
	-- a condition hook: reads this event's qglobals through hs_perl
	cats_ok = function(e)
		return P.n(P.qglobals(e)["gates_dogs"]) == 1
	end,
	-- an action hook
	after_cats = function(e)
		P.client(e):Message(15, "You hear purring.")
	end,
}))
quest.npc({ zone = "test", file = "Data_Gates" }, P.handlers({
	signal = function(e)
		e.self:Say("Signal " .. e.signal .. ".")
	end,
	timer = function(e)
		if e.timer == "bark" then
			e.self:Say("Woof.")
		end
	end,
}))
