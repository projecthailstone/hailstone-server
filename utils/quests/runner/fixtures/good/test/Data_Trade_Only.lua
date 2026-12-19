-- trade is quest data test/Data_Trade_Only; say stays Lua
function event_say(e)
	if e.message:lower():find("hail", 1, true) then
		e.self:Say("Bring me two bone chips.")
	end
end

quest.data("test/Data_Trade_Only")
