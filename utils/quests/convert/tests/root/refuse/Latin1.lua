-- text outside ASCII stays Lua: JSON is UTF-8, the quests are Latin-1 bytes
function event_say(e)
	if(e.message:findi("hail")) then
		e.self:Say("Caf\233.");
	end
end
