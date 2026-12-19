-- refused: quest.npc may not replace the data's say handler
quest.data("test/Ok")
quest.npc({ zone = "test", file = "Register_After" }, {
	say = function(e) e.self:Say("Lua hello.") end,
})
