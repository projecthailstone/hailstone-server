-- a gate inside a chain branch: when the keyword matches and the gate fails the chain still ends
function event_say(e)
	if(e.message:findi("hail")) then
		if(e.other:GetLevel() >= 10) then
			e.self:Say("A seasoned traveller.");
		end
	elseif(e.message:findi("hail")) then
		e.self:Say("Never said.");
	elseif(e.message:findi("bye")) then
		e.self:Say("Farewell.");
		eq.signal(30001, 5);
		eq.set_timer("leave", 1500);
		eq.depop_with_timer();
	end
end

function event_timer(e)
	eq.stop_timer(e.timer);
end
