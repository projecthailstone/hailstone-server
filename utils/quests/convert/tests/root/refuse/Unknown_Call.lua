-- a result of a call the converter does not know
function event_say(e)
	if(e.message:findi("hail") and e.other:HasItem(1001)) then
		e.self:Say("You have it.");
	end
end
