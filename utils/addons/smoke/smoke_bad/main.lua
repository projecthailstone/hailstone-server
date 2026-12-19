hs.command("smoke_bad", function(player, args, reply)
	reply("smoke_bad looping")
	pcall(function() while true do end end) -- a pcall does not save it
	while true do end
end)
