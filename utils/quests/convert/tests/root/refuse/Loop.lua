-- a loop
function event_say(e)
	if(e.message:findi("count")) then
		for i = 1, 3 do
			e.self:Say("Number " .. i);
		end
	end
end
