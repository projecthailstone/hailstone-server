-- zs_systems (slice S5-10 live test, docs/server/zone-state.md 16.3): a door moved by a quest keeps its place across
-- #zonestate save and load. Installed for one zone as <zone>/player.lua by zs_systems_script.sql; removed again by
-- zs_systems_script_off.sql.
--   "zs_sys door"       from a GM: the nearest plain door is moved 6 units on x and y, turned 64 and made 50 bigger
--   "zs_sys where <id>" the door with that door id: where it is and its size
--   "zs_sys make"       from a GM: a door made by the quest (eq.create_door, no content row), 30 units off on x, with the
--                       model of the nearest door (create_door reloads every door from the content rows: run it first)
--   "zs_sys made <id>"  the doors with that door id: the first's place and size, and how many there are
-- The made door's door id: Lua's door:GetID() is the Entity id, which a door never sets (EntityList::AddDoor sets the
-- door's own entity id), so the made door is found by its model and place, and known after by its door id.
local made_door_id = -1

local function line(door)
	return string.format("zs_sys door %d at %.1f %.1f %.1f h %.1f size %d", door:GetDoorID(), door:GetX(), door:GetY(),
		door:GetZ(), door:GetHeading(), door:GetSize())
end

function event_say(e)
	if e.message == "zs_sys door" then
		local best, best_d
		for door in eq.get_entity_list():GetDoorsList().entries do
			if not door:HasDestinationZone() and not door:IsLDoNDoor() and door:GetDoorID() ~= made_door_id then
				local dx, dy = door:GetX() - e.self:GetX(), door:GetY() - e.self:GetY()
				local d = dx * dx + dy * dy
				if best == nil or d < best_d then
					best, best_d = door, d
				end
			end
		end
		if best == nil then
			e.self:Message(15, "zs_sys door: no door in this zone")
			return
		end
		e.self:Message(15, "zs_sys before: " .. line(best))
		best:SetLocation(best:GetX() + 6, best:GetY() + 6, best:GetZ())
		best:SetHeading((best:GetHeading() + 64) % 512)
		best:SetSize(best:GetSize() + 50)
		e.self:Message(15, "zs_sys moved: " .. line(best))
		return
	end
	if e.message == "zs_sys make" then
		local model, best_d
		for door in eq.get_entity_list():GetDoorsList().entries do
			local dx, dy = door:GetX() - e.self:GetX(), door:GetY() - e.self:GetY()
			local d = dx * dx + dy * dy
			if model == nil or d < best_d then
				model, best_d = door:GetDoorName(), d
			end
		end
		if model == nil then
			e.self:Message(15, "zs_sys make: no door in this zone to copy a model from")
			return
		end
		local x, y = e.self:GetX() + 30, e.self:GetY()
		if eq.create_door(model, x, y, e.self:GetZ(), 128, 58, 75) == 0 then
			e.self:Message(15, "zs_sys make: create_door made no door")
			return
		end
		for door in eq.get_entity_list():GetDoorsList().entries do
			if door:GetDoorName() == model and math.abs(door:GetX() - x) < 0.5 and math.abs(door:GetY() - y) < 0.5 then
				made_door_id = door:GetDoorID()
				e.self:Message(15, "zs_sys created: " .. line(door))
				return
			end
		end
		e.self:Message(15, "zs_sys make: create_door made no door")
		return
	end
	local made = string.match(e.message, "^zs_sys made (%d+)$")
	if made then
		made = tonumber(made)
		local first, count = nil, 0
		for door in eq.get_entity_list():GetDoorsList().entries do
			if door:GetDoorID() == made then
				first = first or door
				count = count + 1
			end
		end
		if first == nil then
			e.self:Message(15, string.format("zs_sys made: no door %d", made))
		else
			e.self:Message(15, "zs_sys made: " .. line(first) .. " count " .. count)
		end
		return
	end
	local id = string.match(e.message, "^zs_sys where (%d+)$")
	if id then
		id = tonumber(id)
		for door in eq.get_entity_list():GetDoorsList().entries do
			if door:GetDoorID() == id then
				e.self:Message(15, "zs_sys now: " .. line(door))
				return
			end
		end
		e.self:Message(15, string.format("zs_sys now: no door %d", id))
	end
end
