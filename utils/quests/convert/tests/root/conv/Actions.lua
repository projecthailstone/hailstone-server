-- the remaining actions: spawns, depops, signals, timers, cast, me, money forms, quest.summonitem with charges
function event_say(e)
	if(e.message:findi("summon")) then
		eq.unique_spawn(30002, 0, 0, 10.5, -20, 3, 128);
		quest.spawn2(30003, 12, 0, 1, 2, 3, 0);
		quest.signalwith(30002, 1, 0);
		quest.settimer("again", 30);
		quest.selfcast(25);
		quest.me("The air shimmers.");
		quest.givecash(3, 2, 1);
		quest.summonitem(13006, 5);
	elseif(e.message:findi("leave")) then
		quest.depop();
	end
end
