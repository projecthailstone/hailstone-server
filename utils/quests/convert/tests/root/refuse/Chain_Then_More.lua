-- an if/elseif chain followed by more statements: a rule's stop cannot end only the chain
function event_say(e)
	if(e.message:findi("hail")) then
		e.self:Say("Hello.");
	elseif(e.message:findi("bye")) then
		e.self:Say("Bye.");
	end
	if(e.message:findi("hail")) then
		e.self:Say("Again.");
	end
end
