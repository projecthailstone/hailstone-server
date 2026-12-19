-- The timer runs outside the packet that armed it. Kind 6 records this grant.
local item = @ITEM@
function event_say(e)
	if e.self:Admin() < 255 then return end
	if e.message == "s520 start" and e.self:CountItem(item) == 0 then
		eq.set_timer("s520grant", 20000)
		e.self:Message(15, "s520 timer armed")
	elseif e.message == "s520 count" then
		e.self:Message(15, string.format("s520 count %d", e.self:CountItem(item)))
	elseif e.message == "s520 clean" and e.self:CountItem(item) == 1 then
		e.self:RemoveItem(item, 1)
		e.self:Message(15, string.format("s520 remaining %d", e.self:CountItem(item)))
	end
end
function event_timer(e)
	if e.timer == "s520grant" then
		eq.stop_timer(e.timer)
		e.self:SummonItem(item, 1)
		e.self:Message(15, "s520 grant issued")
	end
end
