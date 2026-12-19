-- Hailstorm test fixture only. Install on a zone without its own player script.
function event_loot(e)
	if e.self:GetName() == "Hailtest" and e.item:GetID() == 13005 then
		eq.log(53, "W18_LOOT_13005")
	end
end
