hs.command("smoke_sandbox", function(player, args, reply)
	local escaped = pcall(require, "../smoke_core/main")
	local denied = not pcall(hs.db.query, "SELECT 1")
	local mobs = not pcall(hs.mob, 1)
	reply(string.format("smoke_sandbox io=%s os=%s debug=%s package=%s require_escape=%s db_denied=%s act_denied=%s player=%s",
		tostring(io), tostring(os), tostring(debug), tostring(package), tostring(escaped), tostring(denied),
		tostring(mobs), type(player)))
end)
