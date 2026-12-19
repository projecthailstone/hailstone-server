-- conditions: faction (both forms), level, class, class name, race, deity, GM, qglobals, buckets, tasks, spells
function event_say(e)
	local qglobals = eq.get_qglobals(e.self, e.other);
	local fac = e.other:GetFaction(e.self);
	if(e.message:findi("hail") and fac <= 4) then
		e.self:Say("Friend!");
	elseif(e.message:findi("hail")) then
		e.self:Say("Go away.");
	elseif(e.message:findi("train") and e.other:GetLevel() >= 20 and e.other:GetClassName() == "Monk") then
		e.self:Say("Train hard.");
	elseif(e.message:findi("train") and 10 > e.other:GetLevel()) then
		e.self:Say("Too young.");
	elseif(e.message:findi("blessing") and e.other:GetRace() == 1 and e.other:GetDeity() ~= 201 and not e.other:GetGM()) then
		e.self:CastSpell(13, e.other:GetID());
	elseif(e.message:findi("token") and qglobals["conv_token"] == "1") then
		quest.setglobal("conv_token", "2", 5, "F");
		e.other:SetBucket("conv_seen", "yes");
	elseif(e.message:findi("token") and qglobals["conv_token"] ~= nil) then
		quest.delglobal("conv_token");
		e.other:DeleteBucket("conv_seen");
	elseif(e.message:findi("bucket") and e.other:GetBucket("conv_seen") == "yes") then
		e.other:Message(MT.Yellow, "You were seen.");
	elseif(e.message:findi("task") and e.other:IsTaskActivityActive(101, 2)) then
		e.other:UpdateTaskActivity(101, 2, 1);
	elseif(e.message:findi("task") and not e.other:IsTaskActive(101)) then
		e.other:AssignTask(101);
	elseif(e.message:findi("spell") and e.other:HasSpellScribed(200)) then
		e.self:Say("You know it.");
	end
end
