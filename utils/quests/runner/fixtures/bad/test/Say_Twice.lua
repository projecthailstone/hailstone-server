-- refused: say is both Lua and quest data
function event_say(e)
	e.self:Say("Lua hello.")
end
quest.data("test/Ok")
