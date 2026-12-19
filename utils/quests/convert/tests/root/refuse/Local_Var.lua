-- a local other than the known ones
function event_say(e)
	local text = "Hello";
	if(e.message:findi("hail")) then
		e.self:Say(text);
	end
end
