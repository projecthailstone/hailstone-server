-- zs_enc_inline (slice S5-9 live test): an encounter that registers an inline function, as the 15 rewritten PEQ files
-- did. A zone state cannot name that function, so the encounter is refused: #zonestate lua lists it refused, and a load
-- into a zone that does not have it does not make it (a note says why). Installed as
-- <zone>/encounters/zs_enc_inline.lua by zs_encounter_script.sql.
local said = 0

function event_encounter_load(e)
	eq.register_player_event(Event.say, function(e)
		if e.message == "zs_enc inline" then
			said = said + 1
			e.self:Message(15, "zs_enc inline said " .. said)
		end
	end)
end
