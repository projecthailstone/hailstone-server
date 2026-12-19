-- zs_qt (slice S5-7 live test): the quest NPC's script, installed as <zone>/<type>.lua by zs_qt_script.sql. When the
-- quest timer zs_qt_fire fires it stops it and tells every client in the zone, with the server's clock and how many
-- times it has fired on this NPC (once, or the load made a second copy). Signal 7 is said too (it is queued for 10
-- minutes and should not come during the test).
function event_timer(e)
	if e.timer ~= "zs_qt_fire" then
		return
	end
	eq.stop_timer("zs_qt_fire")
	local n = (tonumber(e.self:GetEntityVariable("zs_qt_fired")) or 0) + 1
	e.self:SetEntityVariable("zs_qt_fired", tostring(n))
	for c in eq.get_entity_list():GetClientList().entries do
		c:Message(15, string.format("zs_qt fired zs_qt_fire at %d count %d", os.time(), n))
	end
end

function event_signal(e)
	if e.signal ~= 7 then
		return
	end
	for c in eq.get_entity_list():GetClientList().entries do
		c:Message(15, "zs_qt signal 7 at " .. os.time())
	end
end
