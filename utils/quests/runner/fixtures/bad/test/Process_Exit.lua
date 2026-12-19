-- refused: quest Lua has no os.exit (zone-hosts.md 3.7, H5-4d); the call is an error and the zone (here the runner)
-- goes on to report it
function event_say(e)
	os.exit(1)
end
