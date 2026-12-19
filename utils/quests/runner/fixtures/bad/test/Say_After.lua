-- refused: say is both quest data and Lua, the Lua defined after quest.data (it would replace the data's handler)
quest.data("test/Ok")
function event_say(e)
	e.self:Say("Lua hello.")
end
