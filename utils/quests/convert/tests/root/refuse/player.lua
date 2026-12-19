-- a player script: quest.data is for NPC scripts only
function event_say(e)
	if(e.message:findi("hail")) then
		e.self:Message(15, "Hi.");
	end
end
