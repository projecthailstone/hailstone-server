-- if HANDIN then if cond: the hand-in is used up and the inner else could do something else
function event_trade(e)
	local item_lib = require("items");
	if(item_lib.check_turn_in(e.trade, {item1 = 20040})) then
		if(e.other:GetLevel() >= 10) then
			e.self:Say("Good.");
		else
			e.self:Say("Too young.");
		end
	end
	item_lib.return_items(e.self, e.other, e.trade)
end
