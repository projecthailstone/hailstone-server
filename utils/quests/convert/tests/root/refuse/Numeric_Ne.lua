-- P.n(text) ~= N is true for text that is not the number; the data's ne compares text ("3.0" ~= "3"), and two numeric
-- tests joined by or are not a condition list
local P = require("hs_perl")
quest.npc({zone = "refuse", file = "Numeric_Ne"}, P.handlers({
	say = function(e)
		if e.message:findi("hail") ~= nil and P.n(P.qglobals(e)["refuse_step"]) ~= 3 then
			quest.say("Not yet.")
		end
	end,
}))
