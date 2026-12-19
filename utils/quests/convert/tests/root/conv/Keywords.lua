-- keywords: findi with and without ~= nil, joined by or; a pattern character makes a pattern keyword
function event_say(e)
	if(e.message:findi("hail")) then
		e.self:Say("Hail, " .. e.other:GetName() .. "! Ask me about [rats] or the [dogs%s].");
	elseif(e.message:findi("rats") ~= nil or e.message:findi("vermin")) then
		e.self:Say("Rats {everywhere}, " .. e.other:GetCleanName() .. ".");
	elseif(e.message:findi("dogs?")) then
		e.self:Emote("growls at the " .. e.other:GetRaceName() .. " " .. e.other:GetClassName() .. ".");
	end
end
