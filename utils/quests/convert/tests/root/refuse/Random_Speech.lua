-- random speech
function event_say(e)
	if(e.message:findi("hail")) then
		e.self:Say(eq.ChooseRandom("Hello.", "Hi."));
	end
end
