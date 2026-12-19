-- zs_items (slice S5-11 live test, docs/server/zone-state.md 10.2, 16): dropped items in hs_ground_items.
-- Installed for one zone as <zone>/player.lua by zs_items_script.sql (zs_items.sh fills in @ITEM@); removed again by
-- zs_items_script_off.sql. Said by a GM:
--   "zs_items clean"  removes every @ITEM@ from the inventory
--   "zs_items drop"   summons one @ITEM@ to the cursor and drops it on the ground (Client::DropItem: the drop's unit
--                     writes the hs_ground_items row when ZoneState:PersistGroundItems is on)
--   "zs_items count"  how many dropped @ITEM@ lie on the ground in this zone (ground spawns not counted)
local ITEM = @ITEM@

local function on_ground()
	local n = 0
	for o in eq.get_entity_list():GetObjectList().entries do
		if not o:IsGroundSpawn() and o:GetItemID() == ITEM then
			n = n + 1
		end
	end
	return n
end

function event_say(e)
	if e.message == "zs_items clean" then
		e.self:RemoveItem(ITEM, 1000)
		e.self:Message(15, string.format("zs_items clean: %d left", e.self:CountItem(ITEM)))
	elseif e.message == "zs_items drop" then
		e.self:SummonItem(ITEM)
		e.self:DropItem(Slot.Cursor)
		e.self:Message(15, string.format("zs_items dropped: count %d", on_ground()))
	elseif e.message == "zs_items bags" then
		e.self:Message(15, string.format("zs_items bags %d", e.self:CountItem(ITEM)))
	elseif e.message == "zs_items count" then
		e.self:Message(15, string.format("zs_items count %d", on_ground()))
	end
end
