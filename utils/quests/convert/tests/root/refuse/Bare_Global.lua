-- a Perl qglobal scalar read as a bare Lua global (always nil: quest-data.md risk 9)
local P = require("hs_perl")
quest.npc({zone = "refuse", file = "Bare_Global"}, P.handlers({
	say = function(e)
		if e.message:findi("tomer") ~= nil and P.n(FindTomer) == 1 then
			quest.say("Find him.")
		end
	end,
}))
