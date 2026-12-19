-- refused: quest Lua has no package.loadlib (zone-hosts.md 3.7, H5-4d), which would reach libc's exit without os.exit
function event_say(e)
	package.loadlib("libc.so.6", "exit")()
end
