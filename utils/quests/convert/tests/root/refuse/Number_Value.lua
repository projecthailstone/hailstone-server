-- a qglobal compared with a number without P.n is never equal (qglobals are text)
function event_say(e)
	local qglobals = eq.get_qglobals(e.self, e.other);
	if(e.message:findi("hail") and qglobals["x"] == 1) then
		e.self:Say("Never.");
	end
end
