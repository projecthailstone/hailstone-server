-- an if/elseif chain ending in else: rules that stop, the else a rule without keywords
function event_say(e)
	if(e.message:findi("hail")) then
		quest.say("Hello.");
	elseif(e.message:findi("work")) then
		quest.say(string.format("There is work for a %s like you, %s.", e.other:GetClassName(), e.other:GetName()));
		quest.ding();
		quest.exp(250);
	else
		quest.say("What?");
	end
end
