-- items: 13915, 10070
function event_trade(e)
	local item_lib = require("items");

	if(item_lib.check_turn_in(e.trade, {item1 = 13915, item2 = 13915, platinum = 2})) then -- two fangs and 2 platinum
		e.self:Say("A fine pair.");
		e.other:SummonItem(10070, 3);
		e.other:QuestReward(e.self, {copper = 5, exp = 100});
		e.other:Faction(219, 2);
	elseif(item_lib.check_turn_in(e.trade, {item1 = 13915})) then
		e.self:Shout("One fang!");
		e.other:GiveCash(1, 0, 0, 0);
		e.other:AddEXP(50);
	end
	item_lib.return_items(e.self, e.other, e.trade)
end
