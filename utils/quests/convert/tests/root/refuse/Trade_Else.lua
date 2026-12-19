-- an else in a trade: a trade rule needs a hand-in
function event_trade(e)
	local item_lib = require("items");
	if(item_lib.check_turn_in(e.trade, {item1 = 20043})) then
		e.self:Say("Thanks.");
	else
		e.self:Say("I do not need that.");
	end
	item_lib.return_items(e.self, e.other, e.trade)
end
