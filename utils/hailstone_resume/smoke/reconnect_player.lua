-- Client resume, slice C5-4b live test (docs/server/client-resume.md 7.4): counts the zone-in events of each
-- character in this zone, so reconnect.sh can check that a resume fires none of them. Installed for one zone as
-- <zone>/player.lua by reconnect_script.sql; removed again by reconnect_script_off.sql.
--   "c54b reset NAME":  NAME's counts back to 0
--   "c54b counts NAME": "c54b counts NAME enter E connect C disconnect D" to the speaker
-- The counts are data buckets (c54b-<name>-<event>), so they outlive the Client and the zone process.
local function key(name, what)
	return "c54b-" .. string.lower(name) .. "-" .. what
end

local function bump(name, what)
	local n = tonumber(eq.get_data(key(name, what))) or 0
	eq.set_data(key(name, what), tostring(n + 1))
end

local function count(name, what)
	return tonumber(eq.get_data(key(name, what))) or 0
end

function event_enter_zone(e)
	bump(e.self:GetCleanName(), "enter")
end

function event_connect(e)
	bump(e.self:GetCleanName(), "connect")
end

function event_disconnect(e)
	bump(e.self:GetCleanName(), "disconnect")
end

function event_say(e)
	local verb, name = string.match(e.message, "^c54b (%a+) (%S+)$")
	if verb == "reset" then
		for _, what in ipairs({ "enter", "connect", "disconnect" }) do
			eq.set_data(key(name, what), "0")
		end
		e.self:Message(15, "c54b reset " .. name)
	elseif verb == "counts" then
		e.self:Message(15, string.format("c54b counts %s enter %d connect %d disconnect %d", name,
			count(name, "enter"), count(name, "connect"), count(name, "disconnect")))
	end
end
