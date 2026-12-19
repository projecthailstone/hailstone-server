-- a gate inside a chain branch: when the keyword matches and the gate fails the chain still ends
quest.data("conv/Nested_Gate")

function event_timer(e)
	eq.stop_timer(e.timer);
end
