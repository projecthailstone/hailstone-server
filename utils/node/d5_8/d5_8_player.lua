-- d5_8 (slice D5-8 live test, docs/server/hot-patch-ops.md 9.3): which version of this script the zone runs.
-- Installed for one zone as <zone>/player.lua by d5_8_script.sql; live-d5-8.sh rewrites it (d5_8_version.sql) to a new
-- @VERSION@ before each move and sends a global quest reload while the zone moves; removed by d5_8_script_off.sql.
-- "d58 ver":     "d58 VERSION @VERSION@"
-- "d58 phase X": "d58 PHASE X" (live-d5-8.sh waits for it to run the next trial)
function event_say(e)
	local c = e.self
	local phase = string.match(e.message, "^d58 phase (%w+)$")
	if phase ~= nil then
		c:Message(15, "d58 PHASE " .. phase)
	elseif e.message == "d58 ver" then
		c:Message(15, "d58 VERSION @VERSION@")
	end
end
