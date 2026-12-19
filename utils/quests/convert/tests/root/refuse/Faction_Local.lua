-- a faction read once into a local, changed by one rule and tested by a later one: the Lua tests the faction from the
-- start of the event, the data reads it again after the change
function event_trade(e)
	local item_lib = require("items");
	local fac = e.other:GetFaction(e.self);
	if(fac <= 5 and item_lib.check_turn_in(e.trade, {item1 = 20070})) then
		e.self:Say("You will regret that.");
		e.other:Faction(262, -500);
	end
	if(fac <= 5 and item_lib.check_turn_in(e.trade, {item1 = 20071})) then
		e.self:Say("A friend, then.");
		e.other:SummonItem(20072);
	end
	item_lib.return_items(e.self, e.other, e.trade);
end
