-- s5_14 (slice S5-14 live test, docs/server/zone-state.md 13): world routing per zone owner. Installed for one
-- zone as <zone>/player.lua by s5_14_script.sql; removed again by s5_14_script_off.sql.
-- "s514 tell <name>":   a tell from this player to <name>, through world (ServerOP_ChannelMessage, channel 7)
-- "s514 signal <name>": a cross-zone signal 5140 to <name>, through world (ServerOP_CZSignal, sent to the owners)
-- A player of this zone that gets signal 5140 sees "s514 signal 5140 seen by <name>".
function event_say(e)
	local verb, name = string.match(e.message, "^s514 (%a+) (%S+)$")
	if verb == "tell" then
		eq.send_channel_message(e.self, name, 7, 0, 0, 100, "s514 tell to " .. name)
		e.self:Message(15, "s514 tell sent to " .. name)
	elseif verb == "signal" then
		eq.cross_zone_signal_client_by_name(name, 5140)
		e.self:Message(15, "s514 signal sent to " .. name)
	end
end

function event_signal(e)
	if e.signal == 5140 then
		e.self:Message(15, "s514 signal 5140 seen by " .. e.self:GetCleanName())
	end
end
