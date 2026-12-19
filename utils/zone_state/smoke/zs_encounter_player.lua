-- zs_encounter (slice S5-9 live test, docs/server/zone-state.md 16.11): a raid encounter goes on where it was after
-- a #zonestate save and load. Installed for one zone as <zone>/player.lua by zs_encounter_script.sql (zs_encounter.sh
-- fills in @TYPE@); removed again by zs_encounter_script_off.sql.
-- "zs_enc setup": spawns the boss (an NPC of type @TYPE@ with entity variable zs_enc = boss) beside the GM, then loads
--   the two test encounters: zs_enc (registrations by function name: carried) and zs_enc_inline (an inline function:
--   refused, so a load does not make it).
-- "zs_enc hit": signals the boss 1; zs_enc's registered signal handler moves the fight to its next phase.
local TYPE = @TYPE@

function event_say(e)
	local c = e.self
	if e.message == "zs_enc setup" then
		local m = eq.spawn2(TYPE, 0, 0, c:GetX() + 10, c:GetY(), c:GetZ(), c:GetHeading())
		if m == nil or not m.valid then
			c:Message(15, "zs_enc setup: cannot spawn NPC type " .. TYPE)
			return
		end
		m:CastToNPC():SetEntityVariable("zs_enc", "boss")
		eq.load_encounter("zs_enc")
		eq.load_encounter("zs_enc_inline")
		c:Message(15, "zs_enc setup done")
	elseif e.message == "zs_enc hit" then
		eq.signal(TYPE, 1)
	end
end
