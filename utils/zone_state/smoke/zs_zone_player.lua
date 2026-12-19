-- zs_zone (slice S5-2 live test, docs/server/zone-state.md 16): the zone-level state #zonestate saves.
-- Installed for one zone as <zone>/player.lua by zs_zone_script.sql; removed again by zs_zone_script_off.sql.
-- "zs_zone setup" from a GM: a zone variable, two zone timers, and the nearest plain door opened and held open (its
-- close timer off), so the saved state differs from the zone's content in each of them.
function event_say(e)
	if e.message ~= "zs_zone setup" then
		return
	end
	local zone = eq.get_zone()
	zone:SetVariable("zs_zone", "s5-2")
	zone:SetTimer("zs_zone_short", 45000)
	zone:SetTimer("zs_zone_long", 3600000)

	local best, best_d
	for door in eq.get_entity_list():GetDoorsList().entries do
		if not door:HasDestinationZone() and not door:IsLDoNDoor() then
			local dx, dy = door:GetX() - e.self:GetX(), door:GetY() - e.self:GetY()
			local d = dx * dx + dy * dy
			if best == nil or d < best_d then
				best, best_d = door, d
			end
		end
	end
	if best == nil then
		e.self:Message(15, "zs_zone setup: no door in this zone")
		return
	end
	best:SetDisableTimer(true)
	best:ForceOpen(e.self)
	e.self:Message(15, string.format("zs_zone setup done: door %d open, 2 zone timers, zone variable zs_zone",
		best:GetDoorID()))
end
