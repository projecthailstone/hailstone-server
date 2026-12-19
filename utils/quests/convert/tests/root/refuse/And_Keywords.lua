-- keywords joined by and
function event_say(e)
	if(e.message:findi("red") and e.message:findi("rose")) then
		e.self:Say("A red rose.");
	end
end
